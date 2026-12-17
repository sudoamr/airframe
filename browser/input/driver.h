#ifndef AIRSIDE_BROWSER_INPUT_DRIVER_H_
#define AIRSIDE_BROWSER_INPUT_DRIVER_H_

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/types/expected.h"
#include "base/values.h"
#include "content/public/common/drop_data.h"
#include "third_party/blink/public/common/page/drag_operation.h"
#include "airside/browser/input/native_input.h"
#include "airside/browser/input/page_scripts.h"
#include "airside/browser/input/person.h"

namespace content {
class RenderWidgetHost;
class WebContents;
}

namespace airframe {

// A person's hands on one tab: actions are carried out by the simulated
// person (person.h), whose motion is played through NativeInput in real
// time. While reaching, the person looks again between pushes, so targets
// that move are followed. One action at a time.
//
// Targets: "x,y" (CSS px in the viewport), "css=<selector>" (searched in
// the page and its open shadow roots, from an isolated world) or "@<n>"
// (an element tab.read numbered).
class Driver {
 public:
  using Result = base::expected<base::Value, std::string>;
  using Done = base::OnceCallback<void(Result)>;

  Driver(content::WebContents* contents, const std::string& name);
  Driver(const Driver&) = delete;
  Driver& operator=(const Driver&) = delete;
  ~Driver();

  // `when`: a CSS selector; the hand waits on the target until it matches,
  // then reacts (a person's reaction time) and clicks.
  void Click(const std::string& target,
             int count,
             int hold_ms,
             bool right,
             const std::string& when,
             Done done);
  void Hover(const std::string& target, Done done);
  void Type(const std::u16string& text, Done done);
  void Press(const std::string& chord, Done done);
  void Scroll(double dx, double dy, const std::string& at, Done done);
  // Two-finger pinch zoom by `scale`, over `at` (or where the hand is).
  void Pinch(double scale, const std::string& at, Done done);
  // `hold_ms`: press and hold this long before moving (long-press lifts).
  void Drag(const std::string& from, const std::string& to, int hold_ms, Done done);
  // An external drag (from the file manager), not one started by the page.
  void Drop(const std::string& target, content::DropData data, Done done);
  // A freehand stroke with the button held through `points` (viewport px).
  void Draw(const std::vector<person::Point>& points, Done done);
  // The page started a drag while this driver's button is down (from the
  // view delegate). Returns false if none of our drags is in progress.
  static bool OnPageDragStarted(content::WebContents* contents,
                                content::RenderWidgetHost* source,
                                const content::DropData& data,
                                blink::DragOperationsMask allowed);
  // Runs `script` in the isolated world; its last expression is the result.
  // A promise is awaited (`await` works at the top) for up to `timeout_ms`.
  void Eval(const std::string& script, int timeout_ms, Done done);
  // Runs `script` in the driver's isolated world of the tab's main frame,
  // without a person (reading).
  static void RunScript(content::WebContents* contents,
                        const std::string& script,
                        base::OnceCallback<void(base::Value)> done);

 private:
  struct Step {
    double t_ms;  // planned time; also the event's hardware timestamp
    std::function<void()> run;
  };
  using RectCallback =
      base::OnceCallback<void(base::expected<base::DictValue, std::string>)>;

  bool Begin(Done& done);
  void Finish(Result result);
  void Resolve(const std::string& target, RectCallback cb);
  // Moves the hand to `target` (found from `spec`, looked up again between
  // pushes), then calls `then` with the point.
  void ReachThen(const std::string& spec,
                 const person::Rect& target,
                 int buttons,
                 base::OnceCallback<void(person::Point)> then);
  void ReachLook(std::string spec,
                 person::Rect target,
                 int buttons,
                 base::OnceCallback<void(person::Point)> then);
  void Relook(std::string spec,
              person::Rect last,
              int buttons,
              base::OnceCallback<void(person::Point)> then);
  // Plays steps at their times (ms from now); `then` runs at `until_ms` or
  // after the last step, whichever is later.
  void Play(std::vector<Step> steps, double until_ms, base::OnceClosure then);
  void PlayNext(size_t i,
                base::TimeTicks start,
                std::shared_ptr<std::vector<Step>> steps,
                double until_ms,
                base::OnceClosure then);
  void Wait(double ms, base::OnceClosure then);
  // Eval: tries the script's forms in turn (page_scripts.h), then polls a
  // promise until it settles.
  void EvalForm(std::shared_ptr<const page_scripts::EvalForms> forms,
                size_t index,
                base::TimeTicks deadline);
  void EvalAnswer(base::DictValue answer,
                  base::TimeTicks deadline,
                  int delay_ms);
  // Polls the page (about every frame) until `css` matches.
  void WaitFor(std::string css, base::TimeTicks deadline, base::OnceClosure then);
  void ClickAt(int count, int hold_ms, bool right, std::string when, person::Point p);
  void DoClick(person::Point p, int count, int hold_ms, bool right);
  void NextSwipe(std::shared_ptr<std::vector<person::Swipe>> swipes,
                 size_t index,
                 std::string at);
  void SwipeAt(std::shared_ptr<std::vector<person::Swipe>> swipes,
               size_t index,
               std::string at,
               int reaches);
  void DragFrom(std::string from,
                std::string to,
                base::expected<base::DictValue, std::string> rect);
  void DragPress(std::string to, person::Point p);
  void DragTo(std::string to, base::expected<base::DictValue, std::string> rect);
  void DragRelease(person::Point p);
  void DrawFrom(std::vector<person::Point> points, person::Point p);
  // The hand moving: mouse events, or drag-overs while a page drag runs.
  void MoveHand(person::Point p, int buttons);
  void EndPageDrag(person::Point p);

  struct PageDrag {
    raw_ptr<content::RenderWidgetHost> source;
    content::DropData data;
    content::DropData filtered;  // for the target widget
    blink::DragOperationsMask allowed;
    bool entered = false;
    ui::mojom::DragOperation operation = ui::mojom::DragOperation::kNone;
  };
  std::optional<PageDrag> page_drag_;
  bool button_held_ = false;
  void PressKeys(std::vector<person::KeyStroke> strokes, base::OnceClosure then);

  raw_ptr<content::WebContents> contents_;
  NativeInput input_;
  person::Person person_;
  // When the press lands after the last reach sample (from the person).
  double press_after_ms_ = 0;
  int drag_hold_ms_ = 0;
  // The click's target is a text field (page_scripts::FindTarget).
  bool click_field_ = false;
  bool busy_ = false;
  double play_start_uptime_ = 0;
  Done done_;
  bool evaluating_ = false;
  int poll_id_ = 0;  // the promise Eval waits for
  int eval_timeout_s_ = 0;
  base::WeakPtrFactory<Driver> weak_factory_{this};
};

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_INPUT_DRIVER_H_
