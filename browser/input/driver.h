#ifndef TEWAZA_BROWSER_INPUT_DRIVER_H_
#define TEWAZA_BROWSER_INPUT_DRIVER_H_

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
#include "tewaza/browser/input/native_input_mac.h"
#include "tewaza/browser/input/person.h"

namespace content {
class WebContents;
}

namespace tewaza {

// An agent's hands on one tab: turns actions into the person's plans and
// plays them through NativeInput in real time. One action at a time.
//
// Targets: "x,y" (CSS px in the viewport) or "css=<selector>" (searched in
// the page and its open shadow roots, from an isolated world).
class Driver {
 public:
  using Result = base::expected<base::Value, std::string>;
  using Done = base::OnceCallback<void(Result)>;

  Driver(content::WebContents* contents, const std::string& agent);
  Driver(const Driver&) = delete;
  Driver& operator=(const Driver&) = delete;
  ~Driver();

  void Click(const std::string& target, int count, int hold_ms, bool right, Done done);
  void Hover(const std::string& target, Done done);
  void Type(const std::u16string& text, Done done);
  void Press(const std::string& chord, Done done);
  void Scroll(double dx, double dy, const std::string& at, Done done);
  void Drag(const std::string& from, const std::string& to, Done done);
  // Runs `script` in the isolated world; its last expression is the result.
  void Eval(const std::string& script, Done done);

 private:
  struct Step {
    double t_ms;
    std::function<void()> run;
  };
  using RectCallback =
      base::OnceCallback<void(base::expected<base::DictValue, std::string>)>;

  bool Begin(Done& done);
  void Finish(Result result);
  void Resolve(const std::string& target, RectCallback cb);
  // Moves the hand to `target` (a rect), then calls `then` with the point.
  void ReachThen(const person::Rect& target,
                 int buttons,
                 base::OnceCallback<void(person::Point)> then);
  void Play(std::vector<Step> steps, base::OnceClosure then);
  void PlayNext(size_t i,
                base::TimeTicks start,
                std::shared_ptr<std::vector<Step>> steps,
                base::OnceClosure then);
  void Wait(double ms, base::OnceClosure then);
  void DoClick(person::Point p, int count, int hold_ms, bool right);
  void NextSwipe(
      std::shared_ptr<std::vector<std::vector<person::ScrollSample>>> swipes,
      size_t index,
      std::string at);
  void DragFrom(std::string to, base::expected<base::DictValue, std::string> rect);
  void DragPress(std::string to, person::Point p);
  void DragTo(base::expected<base::DictValue, std::string> rect);
  void DragRelease(person::Point p);
  void PressKeys(std::vector<person::KeyStroke> strokes, base::OnceClosure then);

  raw_ptr<content::WebContents> contents_;
  NativeInput input_;
  person::Traits traits_;
  person::Rng rng_;
  std::optional<person::Point> pointer_;
  bool busy_ = false;
  Done done_;
  base::WeakPtrFactory<Driver> weak_factory_{this};
};

}  // namespace tewaza

#endif  // TEWAZA_BROWSER_INPUT_DRIVER_H_
