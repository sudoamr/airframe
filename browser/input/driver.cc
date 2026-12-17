#include "airside/browser/input/driver.h"

#include <algorithm>
#include <map>

#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_widget_host.h"
#include "content/public/browser/render_widget_host_view.h"
#include "content/public/browser/weak_document_ptr.h"
#include "content/public/browser/web_contents.h"
#include "mojo/public/cpp/bindings/callback_helpers.h"
#include "content/public/common/isolated_world_ids.h"
#include "airside/browser/input/page_scripts.h"

namespace airframe {

namespace {

// Our own JavaScript world: sees the DOM, invisible to the page.
constexpr int32_t kOwnWorld = content::ISOLATED_WORLD_ID_CONTENT_END + 1;

uint64_t Seed() {
  return static_cast<uint64_t>(
      (base::TimeTicks::Now() - base::TimeTicks()).InMicroseconds());
}

// Drivers whose button is down, by tab: the page may start a drag.
std::map<content::WebContents*, Driver*>& Holding() {
  static base::NoDestructor<std::map<content::WebContents*, Driver*>> map;
  return *map;
}

person::Rect RectOf(const base::DictValue& d) {
  return {d.FindDouble("x").value_or(0), d.FindDouble("y").value_or(0),
          d.FindDouble("w").value_or(1), d.FindDouble("h").value_or(1)};
}

}  // namespace

Driver::Driver(content::WebContents* contents, const std::string& name)
    : contents_(contents),
      input_(contents),
      person_(person::Traits::ForName(name), Seed()) {}

Driver::~Driver() {
  // The tab is closing (a person's ⌘W, the page's window.close()): the input
  // did its job; an eval has no answer.
  if (done_) {
    std::move(done_).Run(evaluating_ ? Result(base::unexpected("the tab closed"))
                                     : Result(base::Value(base::DictValue().Set(
                                           "tab_closed", true))));
  }
  if (auto it = Holding().find(contents_.get());
      it != Holding().end() && it->second == this) {
    Holding().erase(it);
  }
}

bool Driver::Begin(Done& done) {
  if (busy_) {
    std::move(done).Run(base::unexpected("busy: another action is running"));
    return false;
  }
  if (!input_.Ready()) {
    std::move(done).Run(base::unexpected("the tab has no view yet"));
    return false;
  }
  busy_ = true;
  done_ = std::move(done);
  return true;
}

void Driver::Finish(Result result) {
  busy_ = false;
  evaluating_ = false;
  if (done_) {
    std::move(done_).Run(std::move(result));
  }
}

// ---- targets ---------------------------------------------------------------------

void Driver::Resolve(const std::string& target, RectCallback cb) {
  if (page_scripts::IsElementTarget(target)) {
    contents_->GetPrimaryMainFrame()->ExecuteJavaScriptInIsolatedWorld(
        base::UTF8ToUTF16(page_scripts::FindTarget(target)),
        base::BindOnce(
            [](RectCallback cb, base::Value value) {
              base::DictValue* d = value.GetIfDict();
              if (!d) {
                std::move(cb).Run(base::unexpected("lookup failed"));
                return;
              }
              if (const std::string* error = d->FindString("error")) {
                std::move(cb).Run(base::unexpected(*error));
                return;
              }
              const person::Rect r = RectOf(*d);
              const double vw = d->FindDouble("vw").value_or(0);
              const double vh = d->FindDouble("vh").value_or(0);
              const double cy = r.y + r.h / 2, cx = r.x + r.w / 2;
              if (r.w <= 0 || r.h <= 0) {
                std::move(cb).Run(base::unexpected("the element isn't visible"));
                return;
              }
              if (cy < 0 || cy > vh || cx < 0 || cx > vw) {
                std::move(cb).Run(base::unexpected(
                    "the element is out of view (top " +
                    base::NumberToString(static_cast<int>(r.y)) +
                    "); scroll to it first"));
                return;
              }
              std::move(cb).Run(std::move(*d));
            },
            std::move(cb)),
        kOwnWorld);
    return;
  }
  std::vector<std::string> parts = base::SplitString(
      target, ",", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
  double x, y;
  if (parts.size() == 2 && base::StringToDouble(parts[0], &x) &&
      base::StringToDouble(parts[1], &y)) {
    // A point: a small target around it.
    base::DictValue d;
    d.Set("x", x - 6);
    d.Set("y", y - 6);
    d.Set("w", 12.0);
    d.Set("h", 12.0);
    d.Set("draggable", false);
    std::move(cb).Run(std::move(d));
    return;
  }
  std::move(cb).Run(base::unexpected(
      "target must be \"x,y\", \"css=<selector>\" or \"@<n>\""));
}

void Driver::WaitFor(std::string css, base::TimeTicks deadline, base::OnceClosure then) {
  contents_->GetPrimaryMainFrame()->ExecuteJavaScriptInIsolatedWorld(
      base::UTF8ToUTF16(page_scripts::FindTarget("css=" + css)),
      base::BindOnce(
          [](base::WeakPtr<Driver> self, std::string css,
             base::TimeTicks deadline, base::OnceClosure then,
             base::Value value) {
            if (!self) {
              return;
            }
            const base::DictValue* d = value.GetIfDict();
            if (d && !d->FindString("error")) {
              std::move(then).Run();
              return;
            }
            if (base::TimeTicks::Now() > deadline) {
              self->Finish(base::unexpected("timed out waiting for " + css));
              return;
            }
            base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
                FROM_HERE,
                base::BindOnce(&Driver::WaitFor, self, std::move(css), deadline,
                               std::move(then)),
                base::Milliseconds(8));
          },
          weak_factory_.GetWeakPtr(), css, deadline, std::move(then)),
      kOwnWorld);
}

// ---- playing plans ----------------------------------------------------------------

void Driver::Play(std::vector<Step> steps, double until_ms, base::OnceClosure then) {
  std::stable_sort(steps.begin(), steps.end(),
                   [](const Step& a, const Step& b) { return a.t_ms < b.t_ms; });
  play_start_uptime_ = NativeInput::Uptime();
  PlayNext(0, base::TimeTicks::Now(),
           std::make_shared<std::vector<Step>>(std::move(steps)), until_ms,
           std::move(then));
}

void Driver::PlayNext(size_t i,
                      base::TimeTicks start,
                      std::shared_ptr<std::vector<Step>> steps,
                      double until_ms,
                      base::OnceClosure then) {
  // Run everything that is due, then sleep until the next step.
  const base::TimeTicks now = base::TimeTicks::Now();
  while (i < steps->size() &&
         start + base::Microseconds((*steps)[i].t_ms * 1000) <= now) {
    input_.SetNextEventTime(play_start_uptime_ + (*steps)[i].t_ms / 1000);
    (*steps)[i].run();
    ++i;
  }
  const double next_ms = i < steps->size() ? (*steps)[i].t_ms : until_ms;
  const base::TimeDelta delay = start + base::Microseconds(next_ms * 1000) - now;
  if (i >= steps->size() && delay <= base::TimeDelta()) {
    std::move(then).Run();
    return;
  }
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(&Driver::PlayNext, weak_factory_.GetWeakPtr(), i, start,
                     steps, until_ms, std::move(then)),
      std::max(delay, base::TimeDelta()));
}

void Driver::Wait(double ms, base::OnceClosure then) {
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(
          [](base::WeakPtr<Driver> self, base::OnceClosure then) {
            if (self) {
              std::move(then).Run();
            }
          },
          weak_factory_.GetWeakPtr(), std::move(then)),
      base::Microseconds(ms * 1000));
}

void Driver::ReachThen(const std::string& spec,
                       const person::Rect& target,
                       int buttons,
                       base::OnceCallback<void(person::Point)> then) {
  person_.StartReach();
  ReachLook(spec, target, buttons, std::move(then));
}

void Driver::ReachLook(std::string spec,
                       person::Rect target,
                       int buttons,
                       base::OnceCallback<void(person::Point)> then) {
  person::Person::ReachStep step = person_.Step(target);
  std::vector<Step> steps;
  for (const auto& s : step.samples) {
    steps.push_back({s.t_ms, [this, p = s.p, buttons] { MoveHand(p, buttons); }});
  }
  if (step.done) {
    press_after_ms_ = step.press_after_ms;
    Play(std::move(steps), step.duration_ms,
         base::BindOnce(
             [](base::WeakPtr<Driver> self,
                base::OnceCallback<void(person::Point)> then) {
               if (self) {
                 std::move(then).Run(*self->person_.pointer());
               }
             },
             weak_factory_.GetWeakPtr(), std::move(then)));
    return;
  }
  Play(std::move(steps), step.duration_ms,
       base::BindOnce(&Driver::Relook, weak_factory_.GetWeakPtr(),
                      std::move(spec), target, buttons, std::move(then)));
}

void Driver::Relook(std::string spec,
                    person::Rect last,
                    int buttons,
                    base::OnceCallback<void(person::Point)> then) {
  if (!page_scripts::IsElementTarget(spec)) {
    ReachLook(std::move(spec), last, buttons, std::move(then));
    return;
  }
  // The eyes find the target again: it may have moved.
  Resolve(spec,
          base::BindOnce(
              [](base::WeakPtr<Driver> self, std::string spec, person::Rect last,
                 int buttons, base::OnceCallback<void(person::Point)> then,
                 base::expected<base::DictValue, std::string> rect) {
                if (self) {
                  self->ReachLook(std::move(spec),
                                  rect.has_value() ? RectOf(*rect) : last,
                                  buttons, std::move(then));
                }
              },
              weak_factory_.GetWeakPtr(), spec, last, buttons, std::move(then)));
}

void Driver::DoClick(person::Point p, int count, int hold_ms, bool right) {
  const auto button =
      right ? NativeInput::Button::kRight : NativeInput::Button::kLeft;
  std::vector<Step> steps;
  double t = 0;
  for (int n = 1; n <= count; ++n) {
    const double hold = hold_ms > 0 ? hold_ms * (person_.ClickHoldMs() / 220 + 0.5)
                                    : person_.ClickHoldMs();
    steps.push_back({t, [this, p, button, n] { input_.MouseDown(p, button, n); }});
    t += hold;
    steps.push_back({t, [this, p, button, n] { input_.MouseUp(p, button, n); }});
    if (n < count) {
      t += person_.DoubleClickGapMs();
    }
  }
  // "field": it clicked into a text field (the server needn't wait for a
  // navigation: a field doesn't start one).
  base::DictValue result;
  if (click_field_) {
    result.Set("field", true);
  }
  Play(std::move(steps), 0,
       base::BindOnce(&Driver::Finish, weak_factory_.GetWeakPtr(),
                      base::Value(std::move(result))));
}

void Driver::PressKeys(std::vector<person::KeyStroke> strokes,
                       base::OnceClosure then) {
  std::vector<Step> steps;
  for (const auto& k : strokes) {
    steps.push_back({k.t_ms, [this, k] {
                       if (k.key.code == 0xFFFF) {
                         input_.InsertText(k.key.chars);
                       } else {
                         input_.Key(k.key, k.down);
                       }
                     }});
  }
  Play(std::move(steps), 0, std::move(then));
}

// ---- actions ----------------------------------------------------------------------

void Driver::Click(const std::string& target,
                   int count,
                   int hold_ms,
                   bool right,
                   const std::string& when,
                   Done done) {
  if (!Begin(done)) {
    return;
  }
  Resolve(target,
          base::BindOnce(
              [](base::WeakPtr<Driver> self, std::string target, int count,
                 int hold_ms, bool right, std::string when,
                 base::expected<base::DictValue, std::string> rect) {
                if (!self) {
                  return;
                }
                if (!rect.has_value()) {
                  self->Finish(base::unexpected(rect.error()));
                  return;
                }
                self->click_field_ = rect->FindBool("field").value_or(false);
                self->ReachThen(target, RectOf(*rect), 0,
                                base::BindOnce(&Driver::ClickAt, self, count,
                                               hold_ms, right, std::move(when)));
              },
              weak_factory_.GetWeakPtr(), target, count, hold_ms, right, when));
}

void Driver::ClickAt(int count, int hold_ms, bool right, std::string when, person::Point p) {
  if (when.empty()) {
    Wait(press_after_ms_, base::BindOnce(&Driver::DoClick, weak_factory_.GetWeakPtr(),
                                         p, count, hold_ms, right));
    return;
  }
  // Hand on the target, eyes on the page; react when it changes.
  WaitFor(when, base::TimeTicks::Now() + base::Seconds(60),
          base::BindOnce(
              [](base::WeakPtr<Driver> self, person::Point p, int count,
                 int hold_ms, bool right) {
                if (self) {
                  self->Wait(self->person_.ReactionMs(),
                             base::BindOnce(&Driver::DoClick, self, p, count,
                                            hold_ms, right));
                }
              },
              weak_factory_.GetWeakPtr(), p, count, hold_ms, right));
}

void Driver::Hover(const std::string& target, Done done) {
  if (!Begin(done)) {
    return;
  }
  Resolve(target,
          base::BindOnce(
              [](base::WeakPtr<Driver> self, std::string target,
                 base::expected<base::DictValue, std::string> rect) {
                if (!self) {
                  return;
                }
                if (!rect.has_value()) {
                  self->Finish(base::unexpected(rect.error()));
                  return;
                }
                self->ReachThen(target, RectOf(*rect), 0,
                                base::BindOnce(
                                    [](base::WeakPtr<Driver> self, person::Point) {
                                      if (self) {
                                        self->Finish(base::Value(base::DictValue()));
                                      }
                                    },
                                    self));
              },
              weak_factory_.GetWeakPtr(), target));
}

void Driver::Type(const std::u16string& text, Done done) {
  if (!Begin(done)) {
    return;
  }
  input_.FocusPage();
  PressKeys(person_.Type(text),
            base::BindOnce(&Driver::Finish, weak_factory_.GetWeakPtr(),
                           base::Value(base::DictValue())));
}

void Driver::Press(const std::string& chord, Done done) {
  if (!Begin(done)) {
    return;
  }
  std::vector<std::string> parts = base::SplitString(
      chord, "+", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
  if (parts.empty()) {
    Finish(base::unexpected("nothing to press"));
    return;
  }
  std::vector<person::Key> modifiers;
  for (size_t i = 0; i + 1 < parts.size(); ++i) {
    std::string name = parts[i];
    if (name == "Cmd" || name == "Command") {
      name = "Meta";
    } else if (name == "Option") {
      name = "Alt";
    } else if (name == "Ctrl") {
      name = "Control";
    }
    person::Key m;
    if (!person::KeyForName(name, &m) || !m.modifier) {
      Finish(base::unexpected("unknown modifier " + parts[i]));
      return;
    }
    modifiers.push_back(m);
  }
  person::Key key;
  if (!person::KeyForName(parts.back(), &key)) {
    Finish(base::unexpected("unknown key " + parts.back()));
    return;
  }
  input_.FocusPage();
  PressKeys(person_.Chord(modifiers, key),
            base::BindOnce(&Driver::Finish, weak_factory_.GetWeakPtr(),
                           base::Value(base::DictValue())));
}

void Driver::Scroll(double dx, double dy, const std::string& at, Done done) {
  if (!Begin(done)) {
    return;
  }
  NextSwipe(std::make_shared<std::vector<person::Swipe>>(person_.Scroll(dx, dy)),
            0, at);
}

void Driver::NextSwipe(std::shared_ptr<std::vector<person::Swipe>> swipes,
                       size_t index,
                       std::string at) {
  if (index >= swipes->size()) {
    Finish(base::Value(base::DictValue()));
    return;
  }
  Wait((*swipes)[index].pause_before_ms,
       base::BindOnce(&Driver::SwipeAt, weak_factory_.GetWeakPtr(), swipes,
                      index, std::move(at), 0));
}

void Driver::SwipeAt(std::shared_ptr<std::vector<person::Swipe>> swipes,
                     size_t index,
                     std::string at,
                     int reaches) {
  auto play = base::BindOnce(
      [](base::WeakPtr<Driver> self,
         std::shared_ptr<std::vector<person::Swipe>> swipes, size_t index,
         std::string at, person::Point p) {
        if (!self) {
          return;
        }
        std::vector<Step> steps;
        for (const auto& s : (*swipes)[index].samples) {
          steps.push_back({s.t_ms, [self = self.get(), p, s] {
                             self->input_.Scroll(p, s);
                           }});
        }
        self->Play(std::move(steps), 0,
                   base::BindOnce(&Driver::NextSwipe, self, swipes, index + 1, at));
      },
      weak_factory_.GetWeakPtr(), swipes, index, at);
  const std::optional<person::Point>& pointer = person_.pointer();
  if (at.empty() && pointer && pointer->y > 0) {
    std::move(play).Run(*pointer);
    return;
  }
  // Between swipes the hand checks it is still over what it scrolls (the
  // page may have moved it away) and follows it.
  const std::string spec = at.empty() ? "600,450" : at;
  Resolve(spec,
          base::BindOnce(
              [](base::WeakPtr<Driver> self, std::string spec,
                 base::OnceCallback<void(person::Point)> play, bool started,
                 std::shared_ptr<std::vector<person::Swipe>> swipes, size_t index,
                 int reaches, base::expected<base::DictValue, std::string> rect) {
                if (!self) {
                  return;
                }
                const std::optional<person::Point>& p = self->person_.pointer();
                if (!rect.has_value()) {
                  // Once scrolling, the element may have moved out of view:
                  // the hand stays where it is, over the page.
                  if (started && p && p->y > 0) {
                    std::move(play).Run(*p);
                    return;
                  }
                  self->Finish(base::unexpected(rect.error()));
                  return;
                }
                const person::Rect r = RectOf(*rect);
                if (p && p->x > r.x + 4 && p->x < r.x + r.w - 4 && p->y > r.y + 4 &&
                    p->y < r.y + r.h - 4) {
                  std::move(play).Run(*p);  // over it
                  return;
                }
                if (reaches >= 3 && p) {
                  std::move(play).Run(*p);  // close enough; the swipe goes on
                  return;
                }
                // Reach, then look again before swiping: the hand may have
                // landed beside it, or the page moved meanwhile.
                self->ReachThen(
                    spec, r, 0,
                    base::BindOnce(
                        [](base::WeakPtr<Driver> self,
                           std::shared_ptr<std::vector<person::Swipe>> swipes,
                           size_t index, std::string spec, int reaches,
                           person::Point) {
                          if (self) {
                            self->SwipeAt(swipes, index, spec, reaches + 1);
                          }
                        },
                        self, swipes, index, spec, reaches));
              },
              weak_factory_.GetWeakPtr(), spec, std::move(play), index > 0, swipes,
              index, reaches));
}

void Driver::Pinch(double scale, const std::string& at, Done done) {
  if (!Begin(done)) {
    return;
  }
  auto play = base::BindOnce(
      [](base::WeakPtr<Driver> self, double scale, person::Point p) {
        if (!self) {
          return;
        }
        std::vector<Step> steps;
        for (const auto& s : self->person_.Pinch(scale)) {
          steps.push_back({s.t_ms, [self = self.get(), p, s] {
                             self->input_.Pinch(p, s);
                           }});
        }
        self->Play(std::move(steps), 0,
                   base::BindOnce(&Driver::Finish, self,
                                  base::Value(base::DictValue())));
      },
      weak_factory_.GetWeakPtr(), scale);
  const std::optional<person::Point>& pointer = person_.pointer();
  if (at.empty()) {
    if (!pointer) {
      Finish(base::unexpected("the hand isn't over the page yet; give --at"));
      return;
    }
    std::move(play).Run(*pointer);
    return;
  }
  Resolve(at, base::BindOnce(
                  [](base::WeakPtr<Driver> self, std::string at,
                     base::OnceCallback<void(person::Point)> play,
                     base::expected<base::DictValue, std::string> rect) {
                    if (!self) {
                      return;
                    }
                    if (!rect.has_value()) {
                      self->Finish(base::unexpected(rect.error()));
                      return;
                    }
                    self->ReachThen(at, RectOf(*rect), 0, std::move(play));
                  },
                  weak_factory_.GetWeakPtr(), at, std::move(play)));
}

void Driver::Drag(const std::string& from, const std::string& to, int hold_ms, Done done) {
  if (!Begin(done)) {
    return;
  }
  drag_hold_ms_ = hold_ms;
  Resolve(from, base::BindOnce(&Driver::DragFrom, weak_factory_.GetWeakPtr(), from, to));
}

void Driver::Drop(const std::string& target, content::DropData data, Done done) {
  if (!Begin(done)) {
    return;
  }
  Resolve(target, base::BindOnce(
      [](base::WeakPtr<Driver> self, content::WeakDocumentPtr document,
         content::DropData data,
         base::expected<base::DictValue, std::string> rect) {
        if (!self) {
          return;
        }
        if (!rect.has_value()) {
          self->Finish(base::unexpected(rect.error()));
          return;
        }
        auto* frame = document.AsRenderFrameHostIfValid();
        if (!frame || frame != self->contents_->GetPrimaryMainFrame()) {
          self->Finish(base::unexpected("the page changed before the drop"));
          return;
        }
        auto* widget = frame->GetRenderWidgetHost();
        const person::Rect r = RectOf(*rect);
        const person::Point p{r.x + r.w / 2, r.y + r.h / 2};
        const person::Point s = self->input_.ScreenPoint(p);
        const gfx::PointF client(p.x, p.y), screen(s.x, s.y);
        widget->FilterDropData(&data);
        // Only metadata goes to the renderer until the page accepts the
        // drag. In particular, don't fall back to navigating to a file.
        widget->DragTargetDragEnter(data, client, screen,
                                    blink::kDragOperationCopy, 0,
                                    base::DoNothing());
        auto over = base::BindOnce(
            [](base::WeakPtr<Driver> self, content::WeakDocumentPtr document,
               content::DropData data, gfx::PointF client, gfx::PointF screen,
               ui::mojom::DragOperation op, bool handled) {
              if (!self) {
                return;
              }
              auto* frame = document.AsRenderFrameHostIfValid();
              if (!frame || frame != self->contents_->GetPrimaryMainFrame()) {
                self->Finish(base::unexpected("the page changed during the drop"));
                return;
              }
              auto* widget = frame->GetRenderWidgetHost();
              if (!handled || op == ui::mojom::DragOperation::kNone) {
                widget->DragTargetDragLeave(client, screen);
                self->Finish(base::unexpected("target did not accept the files"));
                return;
              }
              data.operation = op;
              data.document_is_handling_drag = true;
              widget->DragTargetDrop(
                  data, client, screen, 0,
                  mojo::WrapCallbackWithDropHandler(
                      base::BindOnce(&Driver::Finish, self,
                                     base::Value(base::DictValue())),
                      base::BindOnce(&Driver::Finish, self,
                                     base::unexpected("drop interrupted"))));
            },
            self, document, std::move(data), client, screen);
        widget->DragTargetDragOver(
            client, screen, blink::kDragOperationCopy, 0,
            mojo::WrapCallbackWithDefaultInvokeIfNotRun(
                std::move(over), ui::mojom::DragOperation::kNone, false));
      },
      weak_factory_.GetWeakPtr(),
      contents_->GetPrimaryMainFrame()->GetWeakDocumentPtr(), std::move(data)));
}

void Driver::DragFrom(std::string from,
                      std::string to,
                      base::expected<base::DictValue, std::string> rect) {
  if (!rect.has_value()) {
    Finish(base::unexpected(rect.error()));
    return;
  }
  ReachThen(from, RectOf(*rect), 0,
            base::BindOnce(&Driver::DragPress, weak_factory_.GetWeakPtr(),
                           std::move(to)));
}

void Driver::DragPress(std::string to, person::Point p) {
  Wait(press_after_ms_,
       base::BindOnce(
           [](base::WeakPtr<Driver> self, std::string to, person::Point p) {
             if (!self) {
               return;
             }
             self->input_.MouseDown(p, NativeInput::Button::kLeft, 1);
             self->button_held_ = true;
             self->Resolve(to, base::BindOnce(&Driver::DragTo, self, to));
           },
           weak_factory_.GetWeakPtr(), std::move(to), p));
}

void Driver::DragTo(std::string to, base::expected<base::DictValue, std::string> rect) {
  if (!rect.has_value()) {
    button_held_ = false;
    input_.MouseUp(*person_.pointer(), NativeInput::Button::kLeft, 1);
    Finish(base::unexpected(rect.error()));
    return;
  }
  // Grip (or hold for a long press), then move with the button held.
  Wait(std::max<double>(drag_hold_ms_ * (1 + person_.GripMs() / 1000), person_.GripMs()),
       base::BindOnce(
           [](base::WeakPtr<Driver> self, std::string to, person::Rect target) {
             if (self) {
               self->ReachThen(to, target, 1,
                               base::BindOnce(&Driver::DragRelease, self));
             }
           },
           weak_factory_.GetWeakPtr(), std::move(to), RectOf(*rect)));
}

void Driver::DragRelease(person::Point p) {
  Wait(person_.GripMs() * 0.8,
       base::BindOnce(
           [](base::WeakPtr<Driver> self, person::Point p) {
             if (!self) {
               return;
             }
             self->button_held_ = false;
             if (self->page_drag_) {
               self->EndPageDrag(p);  // a drop, not a mouseup
             } else {
               Holding().erase(self->contents_.get());
               self->input_.MouseUp(p, NativeInput::Button::kLeft, 1);
             }
             self->Finish(base::Value(base::DictValue()));
           },
           weak_factory_.GetWeakPtr(), p));
}

void Driver::Draw(const std::vector<person::Point>& points, Done done) {
  if (!Begin(done)) {
    return;
  }
  if (points.size() < 2) {
    Finish(base::unexpected("draw needs at least two points"));
    return;
  }
  const person::Point first = points[0];
  ReachThen(base::NumberToString(first.x) + "," + base::NumberToString(first.y),
            {first.x - 3, first.y - 3, 6, 6}, 0,
            base::BindOnce(&Driver::DrawFrom, weak_factory_.GetWeakPtr(), points));
}

void Driver::DrawFrom(std::vector<person::Point> points, person::Point p) {
  Wait(press_after_ms_,
       base::BindOnce(
           [](base::WeakPtr<Driver> self, std::vector<person::Point> points,
              person::Point p) {
             if (!self) {
               return;
             }
             self->input_.MouseDown(p, NativeInput::Button::kLeft, 1);
             self->button_held_ = true;
             points.erase(points.begin());
             std::vector<Step> steps;
             const double grip = self->person_.GripMs() * 0.5;
             for (const auto& s : self->person_.Trace(points)) {
               steps.push_back({grip + s.t_ms, [self = self.get(), q = s.p] {
                                  self->MoveHand(q, 1);
                                }});
             }
             self->Play(std::move(steps), 0,
                        base::BindOnce(&Driver::DragRelease, self,
                                       *self->person_.pointer()));
           },
           weak_factory_.GetWeakPtr(), std::move(points), p));
}

// ---- page drags -------------------------------------------------------------------

// static
bool Driver::OnPageDragStarted(content::WebContents* contents,
                               content::RenderWidgetHost* source,
                               const content::DropData& data,
                               blink::DragOperationsMask allowed) {
  auto it = Holding().find(contents);
  if (it == Holding().end() || !it->second->button_held_) {
    return false;  // a person's drag: AppKit handles it as usual
  }
  it->second->page_drag_ = PageDrag{source, data, content::DropData(), allowed};
  return true;
}

void Driver::MoveHand(person::Point p, int buttons) {
  if (buttons) {
    Holding()[contents_.get()] = this;
  }
  if (!page_drag_) {
    input_.MouseMove(p, buttons);
    return;
  }
  // During a system drag the page gets drag events, not mouse moves.
  content::RenderWidgetHost* target =
      contents_->GetRenderWidgetHostView()
          ? contents_->GetRenderWidgetHostView()->GetRenderWidgetHost()
          : nullptr;
  if (!target) {
    return;
  }
  const gfx::PointF client(p.x, p.y);
  const person::Point s = input_.ScreenPoint(p);
  const gfx::PointF screen(s.x, s.y);
  auto remember = base::BindOnce(
      [](base::WeakPtr<Driver> self, ui::mojom::DragOperation op,
         bool document_is_handling_drag) {
        if (self && self->page_drag_) {
          // What the page last said; the drop carries it (as WebDragDest's
          // UpdateDragOperation does), or Blink runs the default action.
          self->page_drag_->operation = op;
          self->page_drag_->filtered.operation = op;
          self->page_drag_->filtered.document_is_handling_drag =
              document_is_handling_drag;
        }
      },
      weak_factory_.GetWeakPtr());
  if (!page_drag_->entered) {
    // As AppKit's drag destination (WebDragDest) does: filter the data for
    // the target widget, then enter.
    page_drag_->entered = true;
    page_drag_->filtered = page_drag_->data;
    target->FilterDropData(&page_drag_->filtered);
    target->DragTargetDragEnter(page_drag_->filtered, client, screen,
                                page_drag_->allowed, 0, std::move(remember));
  } else {
    target->DragTargetDragOver(client, screen, page_drag_->allowed, 0,
                               std::move(remember));
  }
}

void Driver::EndPageDrag(person::Point p) {
  Holding().erase(contents_.get());
  PageDrag drag = std::move(*page_drag_);
  page_drag_.reset();
  input_.ForgetButtons();
  content::RenderWidgetHost* target =
      contents_->GetRenderWidgetHostView()
          ? contents_->GetRenderWidgetHostView()->GetRenderWidgetHost()
          : nullptr;
  const gfx::PointF client(p.x, p.y);
  const person::Point s = input_.ScreenPoint(p);
  const gfx::PointF screen(s.x, s.y);
  const bool dropped =
      target && drag.entered && drag.operation != ui::mojom::DragOperation::kNone;
  // The source widget (the page's main widget for drags it started); looked
  // up again when the callback runs, in case the page went away.
  auto end_source = base::BindOnce(
      [](base::WeakPtr<content::WebContents> contents, gfx::PointF client,
         gfx::PointF screen, ui::mojom::DragOperation op) {
        content::RenderWidgetHostView* view =
            contents ? contents->GetRenderWidgetHostView() : nullptr;
        if (content::RenderWidgetHost* source =
                view ? view->GetRenderWidgetHost() : nullptr) {
          source->DragSourceEndedAt(client, screen, op, base::DoNothing());
          source->DragSourceSystemDragEnded();
        }
      },
      contents_->GetWeakPtr(), client, screen,
      dropped ? drag.operation : ui::mojom::DragOperation::kNone);
  if (dropped) {
    contents_->Focus();
    // The source hears the drag ended after the drop is done (AppKit order).
    target->DragTargetDrop(drag.filtered, client, screen, 0,
                           std::move(end_source));
    return;
  }
  if (target && drag.entered) {
    target->DragTargetDragLeave(client, screen);
  }
  std::move(end_source).Run();
}

void Driver::Eval(const std::string& script, int timeout_ms, Done done) {
  if (!Begin(done)) {
    return;
  }
  evaluating_ = true;
  eval_timeout_s_ = (timeout_ms + 999) / 1000;
  EvalForm(std::make_shared<const page_scripts::EvalForms>(
               page_scripts::EvalFormsFor(script)),
           0, base::TimeTicks::Now() + base::Milliseconds(timeout_ms));
}

void Driver::EvalForm(std::shared_ptr<const page_scripts::EvalForms> forms,
                      size_t index,
                      base::TimeTicks deadline) {
  if (index >= forms->forms.size()) {
    Finish(
        base::unexpected("failed: SyntaxError (the script doesn't compile)"));
    return;
  }
  RunScript(contents_, forms->forms[index],
            base::BindOnce(
                [](base::WeakPtr<Driver> self,
                   std::shared_ptr<const page_scripts::EvalForms> forms,
                   size_t index, base::TimeTicks deadline, base::Value value) {
                  if (!self) {
                    return;
                  }
                  if (forms->raw_last && index + 1 == forms->forms.size()) {
                    self->Finish(std::move(value));  // the script as given
                    return;
                  }
                  base::DictValue* answer = value.GetIfDict();
                  if (!answer && static_cast<int>(index) == forms->check) {
                    self->Finish(base::unexpected(
                        "failed: SyntaxError (the script doesn't compile)"));
                    return;
                  }
                  if (!answer || answer->FindBool("compiled")) {
                    // This form doesn't compile, or only checked that the
                    // script does: the next one.
                    self->EvalForm(std::move(forms), index + 1, deadline);
                    return;
                  }
                  self->EvalAnswer(std::move(*answer), deadline, 0);
                },
                weak_factory_.GetWeakPtr(), forms, index, deadline));
}

void Driver::EvalAnswer(base::DictValue answer,
                        base::TimeTicks deadline,
                        int delay_ms) {
  if (answer.FindBool("done").value_or(false)) {
    if (const std::string* error = answer.FindString("error")) {
      Finish(base::unexpected("failed: " + *error));
      return;
    }
    std::optional<base::Value> value = answer.Extract("value");
    Finish(value ? std::move(*value) : base::Value());
    return;
  }
  if (answer.FindBool("gone").value_or(false)) {
    Finish(base::unexpected(
        "failed: the page went away before the promise settled"));
    return;
  }
  // A promise: {"airside_eval": id} at first, then {"pending": true}.
  if (std::optional<int> id = answer.FindInt("airside_eval")) {
    poll_id_ = *id;
  }
  if (base::TimeTicks::Now() > deadline) {
    Finish(base::unexpected("timeout: the promise didn't settle in " +
                            base::NumberToString(eval_timeout_s_) + " s"));
    return;
  }
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(
          [](base::WeakPtr<Driver> self, base::TimeTicks deadline,
             int delay_ms) {
            if (!self) {
              return;
            }
            RunScript(
                self->contents_, page_scripts::EvalPoll(self->poll_id_),
                base::BindOnce(
                    [](base::WeakPtr<Driver> self, base::TimeTicks deadline,
                       int delay_ms, base::Value value) {
                      if (!self) {
                        return;
                      }
                      base::DictValue* answer = value.GetIfDict();
                      self->EvalAnswer(
                          answer ? std::move(*answer)
                                 : base::DictValue().Set("gone", true),
                          deadline, std::clamp(delay_ms * 2, 4, 50));
                    },
                    self, deadline, delay_ms));
          },
          weak_factory_.GetWeakPtr(), deadline, delay_ms),
      base::Milliseconds(delay_ms));
}

// static
void Driver::RunScript(content::WebContents* contents,
                       const std::string& script,
                       base::OnceCallback<void(base::Value)> done) {
  contents->GetPrimaryMainFrame()->ExecuteJavaScriptInIsolatedWorld(
      base::UTF8ToUTF16(script), std::move(done), kOwnWorld);
}

}  // namespace airframe
