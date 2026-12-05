#include "tewaza/browser/input/driver.h"

#include <algorithm>
#include <map>

#include "base/no_destructor.h"
#include "content/public/browser/render_widget_host.h"
#include "content/public/browser/render_widget_host_view.h"

#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/common/isolated_world_ids.h"

namespace tewaza {

namespace {

// The agent's own JavaScript world: sees the DOM, invisible to the page.
constexpr int32_t kAgentWorld = content::ISOLATED_WORLD_ID_CONTENT_END + 1;

uint64_t Seed() {
  return static_cast<uint64_t>(
      (base::TimeTicks::Now() - base::TimeTicks()).InMicroseconds());
}

constexpr char kFindScript[] = R"JS((sel) => {
  const find = (root) => {
    const el = root.querySelector(sel);
    if (el) return el;
    for (const n of root.querySelectorAll("*")) {
      if (n.shadowRoot) { const f = find(n.shadowRoot); if (f) return f; }
    }
    return null;
  };
  const el = find(document);
  if (!el) return {error: "no element matches " + sel};
  const r = el.getBoundingClientRect();
  return {x: r.left, y: r.top, w: r.width, h: r.height,
          vw: innerWidth, vh: innerHeight,
          draggable: !!(el.closest && el.closest('[draggable="true"]'))};
})JS";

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

Driver::Driver(content::WebContents* contents, const std::string& agent)
    : contents_(contents),
      input_(contents),
      traits_(person::Traits::ForName(agent)),
      rng_(Seed()) {}

Driver::~Driver() {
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
  if (done_) {
    std::move(done_).Run(std::move(result));
  }
}

// ---- targets ---------------------------------------------------------------------

void Driver::Resolve(const std::string& target, RectCallback cb) {
  if (base::StartsWith(target, "css=")) {
    std::string json;
    base::JSONWriter::Write(base::Value(target.substr(4)), &json);
    const std::string script = std::string("(") + kFindScript + ")(" + json + ")";
    contents_->GetPrimaryMainFrame()->ExecuteJavaScriptInIsolatedWorld(
        base::UTF8ToUTF16(script),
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
        kAgentWorld);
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
  std::move(cb).Run(base::unexpected("target must be \"x,y\" or \"css=<selector>\""));
}

// ---- playing plans ----------------------------------------------------------------

void Driver::Play(std::vector<Step> steps, base::OnceClosure then) {
  if (steps.empty()) {
    std::move(then).Run();
    return;
  }
  const double t0 = std::min_element(steps.begin(), steps.end(),
                                     [](const Step& a, const Step& b) {
                                       return a.t_ms < b.t_ms;
                                     })->t_ms;
  for (Step& s : steps) {
    s.t_ms -= t0;
  }
  std::stable_sort(steps.begin(), steps.end(),
                   [](const Step& a, const Step& b) { return a.t_ms < b.t_ms; });
  play_start_uptime_ = NativeInput::Uptime();
  PlayNext(0, base::TimeTicks::Now(),
           std::make_shared<std::vector<Step>>(std::move(steps)), std::move(then));
}

void Driver::PlayNext(size_t i,
                      base::TimeTicks start,
                      std::shared_ptr<std::vector<Step>> steps,
                      base::OnceClosure then) {
  // Run everything that is due, then sleep until the next step.
  const base::TimeTicks now = base::TimeTicks::Now();
  while (i < steps->size() &&
         start + base::Microseconds((*steps)[i].t_ms * 1000) <= now) {
    input_.SetNextEventTime(play_start_uptime_ + (*steps)[i].t_ms / 1000);
    (*steps)[i].run();
    ++i;
  }
  if (i >= steps->size()) {
    std::move(then).Run();
    return;
  }
  const base::TimeDelta delay =
      start + base::Microseconds((*steps)[i].t_ms * 1000) - now;
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(&Driver::PlayNext, weak_factory_.GetWeakPtr(), i, start,
                     steps, std::move(then)),
      delay);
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

void Driver::ReachThen(const person::Rect& target,
                       int buttons,
                       base::OnceCallback<void(person::Point)> then) {
  if (!pointer_) {
    // The pointer comes in from above the page (the toolbar), as it does when
    // a person moves onto a page.
    pointer_ = person::Point{
        std::clamp(rng_.Normal(target.center().x, 220), 20.0, 1100.0), -30};
  }
  const person::Point aim = person::AimPoint(rng_, traits_, target);
  std::vector<person::MouseSample> samples =
      person::PlanReach(rng_, traits_, *pointer_, aim, target);
  person::Point end = samples.empty() ? *pointer_ : samples.back().p;
  std::vector<Step> steps;
  for (const auto& s : samples) {
    steps.push_back({s.t_ms, [this, p = s.p, buttons] { MoveHand(p, buttons); }});
  }
  pointer_ = end;
  Play(std::move(steps), base::BindOnce(std::move(then), end));
}

void Driver::DoClick(person::Point p, int count, int hold_ms, bool right) {
  const auto button =
      right ? NativeInput::Button::kRight : NativeInput::Button::kLeft;
  std::vector<Step> steps;
  double t = 0;
  for (int n = 1; n <= count; ++n) {
    const double hold =
        hold_ms > 0 ? hold_ms * rng_.LogNormal(1.05, 0.06)
                    : person::ClickHoldMs(rng_, traits_);
    steps.push_back({t, [this, p, button, n] { input_.MouseDown(p, button, n); }});
    t += hold;
    steps.push_back({t, [this, p, button, n] { input_.MouseUp(p, button, n); }});
    t += person::DoubleClickGapMs(rng_);
  }
  Play(std::move(steps), base::BindOnce(&Driver::Finish, weak_factory_.GetWeakPtr(),
                                        base::Value(base::DictValue())));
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
  Play(std::move(steps), std::move(then));
}

// ---- actions ----------------------------------------------------------------------

void Driver::Click(const std::string& target,
                   int count,
                   int hold_ms,
                   bool right,
                   Done done) {
  if (!Begin(done)) {
    return;
  }
  Resolve(target, base::BindOnce(
                      [](base::WeakPtr<Driver> self, int count, int hold_ms,
                         bool right,
                         base::expected<base::DictValue, std::string> rect) {
                        if (!self) {
                          return;
                        }
                        if (!rect.has_value()) {
                          self->Finish(base::unexpected(rect.error()));
                          return;
                        }
                        self->ReachThen(
                            RectOf(*rect), 0,
                            base::BindOnce(
                                [](base::WeakPtr<Driver> self, int count,
                                   int hold_ms, bool right, person::Point p) {
                                  if (!self) {
                                    return;
                                  }
                                  self->Wait(
                                      person::SettleBeforePressMs(self->rng_,
                                                                  self->traits_),
                                      base::BindOnce(&Driver::DoClick, self, p,
                                                     count, hold_ms, right));
                                },
                                self, count, hold_ms, right));
                      },
                      weak_factory_.GetWeakPtr(), count, hold_ms, right));
}

void Driver::Hover(const std::string& target, Done done) {
  if (!Begin(done)) {
    return;
  }
  Resolve(target,
          base::BindOnce(
              [](base::WeakPtr<Driver> self,
                 base::expected<base::DictValue, std::string> rect) {
                if (!self) {
                  return;
                }
                if (!rect.has_value()) {
                  self->Finish(base::unexpected(rect.error()));
                  return;
                }
                self->ReachThen(RectOf(*rect), 0,
                                base::BindOnce(
                                    [](base::WeakPtr<Driver> self, person::Point) {
                                      if (self) {
                                        self->Finish(base::Value(base::DictValue()));
                                      }
                                    },
                                    self));
              },
              weak_factory_.GetWeakPtr()));
}

void Driver::Type(const std::u16string& text, Done done) {
  if (!Begin(done)) {
    return;
  }
  input_.FocusPage();
  PressKeys(person::PlanTyping(rng_, traits_, text),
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
  PressKeys(person::PlanChord(rng_, traits_, modifiers, key),
            base::BindOnce(&Driver::Finish, weak_factory_.GetWeakPtr(),
                           base::Value(base::DictValue())));
}

void Driver::Scroll(double dx, double dy, const std::string& at, Done done) {
  if (!Begin(done)) {
    return;
  }
  // Split the plan into swipes; between swipes the hand checks it is still
  // over what it scrolls (the page may have moved it away) and follows it.
  auto swipes = std::make_shared<std::vector<std::vector<person::ScrollSample>>>();
  for (const auto& s : person::PlanScroll(rng_, traits_, dx, dy)) {
    if (s.phase == person::kBegan || swipes->empty()) {
      swipes->emplace_back();
    }
    swipes->back().push_back(s);
  }
  NextSwipe(swipes, 0, at.empty() ? std::string() : at);
}

void Driver::NextSwipe(
    std::shared_ptr<std::vector<std::vector<person::ScrollSample>>> swipes,
    size_t index,
    std::string at) {
  if (index >= swipes->size()) {
    Finish(base::Value(base::DictValue()));
    return;
  }
  auto play = base::BindOnce(
      [](base::WeakPtr<Driver> self,
         std::shared_ptr<std::vector<std::vector<person::ScrollSample>>> swipes,
         size_t index, std::string at, person::Point p) {
        if (!self) {
          return;
        }
        std::vector<Step> steps;
        for (const auto& s : (*swipes)[index]) {
          steps.push_back({s.t_ms, [self = self.get(), p, s] {
                             self->input_.Scroll(p, s);
                           }});
        }
        // The gap before the next swipe is part of the hand's rhythm.
        const double gap = std::clamp(self->rng_.LogNormal(160, 0.35), 60.0, 500.0);
        self->Play(std::move(steps),
                   base::BindOnce(&Driver::Wait, self, gap,
                                  base::BindOnce(&Driver::NextSwipe, self,
                                                 swipes, index + 1, at)));
      },
      weak_factory_.GetWeakPtr(), swipes, index, at);
  const bool over_page = pointer_ && pointer_->y > 0;
  if (at.empty() && over_page) {
    std::move(play).Run(*pointer_);
    return;
  }
  // Put the hand over the element (or the page) if it isn't there.
  Resolve(at.empty() ? "600,450" : at,
          base::BindOnce(
              [](base::WeakPtr<Driver> self,
                 base::OnceCallback<void(person::Point)> play, bool started,
                 base::expected<base::DictValue, std::string> rect) {
                if (!self) {
                  return;
                }
                if (!rect.has_value()) {
                  // Once scrolling, the element may have moved out of view:
                  // the hand stays where it is, over the page.
                  if (started && self->pointer_ && self->pointer_->y > 0) {
                    std::move(play).Run(*self->pointer_);
                    return;
                  }
                  self->Finish(base::unexpected(rect.error()));
                  return;
                }
                const person::Rect r = RectOf(*rect);
                const person::Point* p = self->pointer_ ? &*self->pointer_ : nullptr;
                if (p && p->x > r.x + 4 && p->x < r.x + r.w - 4 &&
                    p->y > r.y + 4 && p->y < r.y + r.h - 4) {
                  std::move(play).Run(*p);  // still over it
                  return;
                }
                self->ReachThen(r, 0, std::move(play));
              },
              weak_factory_.GetWeakPtr(), std::move(play), index > 0));
}

void Driver::Drag(const std::string& from, const std::string& to, Done done) {
  if (!Begin(done)) {
    return;
  }
  Resolve(from, base::BindOnce(&Driver::DragFrom, weak_factory_.GetWeakPtr(), to));
}

void Driver::DragFrom(std::string to,
                      base::expected<base::DictValue, std::string> rect) {
  if (!rect.has_value()) {
    Finish(base::unexpected(rect.error()));
    return;
  }
  ReachThen(RectOf(*rect), 0,
            base::BindOnce(&Driver::DragPress, weak_factory_.GetWeakPtr(),
                           std::move(to)));
}

void Driver::DragPress(std::string to, person::Point p) {
  Wait(person::SettleBeforePressMs(rng_, traits_),
       base::BindOnce(
           [](base::WeakPtr<Driver> self, std::string to, person::Point p) {
             if (!self) {
               return;
             }
             self->input_.MouseDown(p, NativeInput::Button::kLeft, 1);
             self->button_held_ = true;
             self->Resolve(to, base::BindOnce(&Driver::DragTo, self));
           },
           weak_factory_.GetWeakPtr(), std::move(to), p));
}

void Driver::DragTo(base::expected<base::DictValue, std::string> rect) {
  if (!rect.has_value()) {
    button_held_ = false;
    input_.MouseUp(*pointer_, NativeInput::Button::kLeft, 1);
    Finish(base::unexpected(rect.error()));
    return;
  }
  // Grip, then move with the button held (drag events).
  Wait(std::clamp(rng_.LogNormal(110, 0.4), 40.0, 400.0),
       base::BindOnce(
           [](base::WeakPtr<Driver> self, person::Rect target) {
             if (self) {
               self->ReachThen(target, 1,
                               base::BindOnce(&Driver::DragRelease, self));
             }
           },
           weak_factory_.GetWeakPtr(), RectOf(*rect)));
}

void Driver::DragRelease(person::Point p) {
  Wait(std::clamp(rng_.LogNormal(90, 0.4), 30.0, 400.0),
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

void Driver::Eval(const std::string& script, Done done) {
  if (!Begin(done)) {
    return;
  }
  contents_->GetPrimaryMainFrame()->ExecuteJavaScriptInIsolatedWorld(
      base::UTF8ToUTF16(script),
      base::BindOnce(
          [](base::WeakPtr<Driver> self, base::Value value) {
            if (self) {
              self->Finish(std::move(value));
            }
          },
          weak_factory_.GetWeakPtr()),
      kAgentWorld);
}

}  // namespace tewaza
