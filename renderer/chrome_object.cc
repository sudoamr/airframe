#include "airside/renderer/chrome_object.h"

#include <string>
#include <string_view>

#include "base/functional/bind.h"
#include "base/task/single_thread_task_runner.h"
#include "content/public/renderer/chrome_object_extensions_utils.h"
#include "content/public/renderer/render_frame.h"
#include "net/http/http_connection_info.h"
#include "third_party/blink/public/platform/task_type.h"
#include "third_party/blink/public/platform/web_url_response.h"
#include "third_party/blink/public/web/web_document_loader.h"
#include "third_party/blink/public/web/web_local_frame.h"
#include "third_party/blink/public/web/web_navigation_type.h"
#include "third_party/blink/public/web/web_performance_timings.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-persistent-handle.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-template.h"

namespace airframe {

namespace {

v8::Local<v8::String> Str(v8::Isolate* isolate, std::string_view s) {
  return v8::String::NewFromUtf8(isolate, s.data(),
                                 v8::NewStringType::kInternalized, s.size())
      .ToLocalChecked();
}

// ---- chrome.loadTimes / chrome.csi (same values Chrome computes) -----------

std::string_view NavigationTypeName(blink::WebNavigationType type) {
  switch (type) {
    case blink::kWebNavigationTypeLinkClicked:
      return "LinkClicked";
    case blink::kWebNavigationTypeFormSubmitted:
      return "FormSubmitted";
    case blink::kWebNavigationTypeBackForward:
    case blink::kWebNavigationTypeRestore:
      return "BackForward";
    case blink::kWebNavigationTypeReload:
      return "Reload";
    case blink::kWebNavigationTypeFormResubmittedBackForward:
    case blink::kWebNavigationTypeFormResubmittedReload:
      return "Resubmitted";
    case blink::kWebNavigationTypeOther:
      return "Other";
  }
  return "";
}

int CsiTransition(blink::WebNavigationType type) {
  switch (type) {
    case blink::kWebNavigationTypeLinkClicked:
    case blink::kWebNavigationTypeFormSubmitted:
    case blink::kWebNavigationTypeFormResubmittedBackForward:
    case blink::kWebNavigationTypeFormResubmittedReload:
      return 0;
    case blink::kWebNavigationTypeBackForward:
    case blink::kWebNavigationTypeRestore:
      return 6;
    case blink::kWebNavigationTypeReload:
      return 16;
    case blink::kWebNavigationTypeOther:
      return 15;
  }
  return 15;
}

void EmptySetter(v8::Local<v8::Name>,
                 v8::Local<v8::Value>,
                 const v8::PropertyCallbackInfo<v8::Boolean>&) {}

void DataGetter(v8::Local<v8::Name>,
                const v8::PropertyCallbackInfo<v8::Value>& info) {
  info.GetReturnValue().Set(info.DataV2().As<v8::Value>());
}

bool DefineNative(v8::Local<v8::Context> context,
                  v8::Local<v8::Object> object,
                  std::string_view name,
                  v8::Local<v8::Value> value) {
  return object
      ->SetNativeDataProperty(context, Str(v8::Isolate::GetCurrent(), name),
                              DataGetter, EmptySetter, value)
      .FromMaybe(false);
}

void LoadTimes(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  blink::WebLocalFrame* frame = blink::WebLocalFrame::FrameForCurrentContext();
  blink::WebDocumentLoader* loader = frame ? frame->GetDocumentLoader() : nullptr;
  if (!loader) {
    info.GetReturnValue().SetNull();
    return;
  }
  const blink::WebURLResponse& response = loader->GetWebResponse();
  blink::WebPerformanceTimings t = frame->PerformanceTimings();
  const double request_time = t.ToEpochTime().InSecondsF();
  v8::Local<v8::Context> ctx = isolate->GetCurrentContext();
  v8::Local<v8::Object> o = v8::Object::New(isolate);
  auto num = [&](double v) { return v8::Number::New(isolate, v); };
  auto boolean = [&](bool v) { return v8::Boolean::New(isolate, v); };
  auto str = [&](std::string_view v) {
    return v8::String::NewFromUtf8(isolate, v.data(), v8::NewStringType::kNormal,
                                   v.size())
        .ToLocalChecked();
  };
  const std::string alpn = response.AlpnNegotiatedProtocol().Utf8();
  if (!DefineNative(ctx, o, "requestTime", num(request_time)) ||
      !DefineNative(ctx, o, "startLoadTime", num(request_time)) ||
      !DefineNative(ctx, o, "commitLoadTime",
                    num(t.ToEpochTime(t.response_start).InSecondsF())) ||
      !DefineNative(
          ctx, o, "finishDocumentLoadTime",
          num(t.ToEpochTime(t.dom_content_loaded_event_end).InSecondsF())) ||
      !DefineNative(ctx, o, "finishLoadTime",
                    num(t.ToEpochTime(t.load_event_end).InSecondsF())) ||
      !DefineNative(ctx, o, "firstPaintTime",
                    num(t.ToEpochTime(t.first_paint).InSecondsF())) ||
      !DefineNative(ctx, o, "firstPaintAfterLoadTime", num(0.0)) ||
      !DefineNative(ctx, o, "navigationType",
                    str(NavigationTypeName(loader->GetNavigationType()))) ||
      !DefineNative(ctx, o, "wasFetchedViaSpdy",
                    boolean(response.WasFetchedViaSPDY())) ||
      !DefineNative(ctx, o, "wasNpnNegotiated",
                    boolean(response.WasAlpnNegotiated())) ||
      !DefineNative(ctx, o, "npnNegotiatedProtocol", str(alpn)) ||
      !DefineNative(ctx, o, "wasAlternateProtocolAvailable",
                    boolean(response.WasAlternateProtocolAvailable())) ||
      !DefineNative(ctx, o, "connectionInfo",
                    str(net::HttpConnectionInfoToString(
                        response.ConnectionInfo())))) {
    info.GetReturnValue().SetNull();
    return;
  }
  info.GetReturnValue().Set(o);
}

void Csi(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  blink::WebLocalFrame* frame = blink::WebLocalFrame::FrameForCurrentContext();
  blink::WebDocumentLoader* loader = frame ? frame->GetDocumentLoader() : nullptr;
  if (!loader) {
    info.GetReturnValue().SetNull();
    return;
  }
  blink::WebPerformanceTimings t = frame->PerformanceTimings();
  v8::Local<v8::Context> ctx = isolate->GetCurrentContext();
  v8::Local<v8::Object> o = v8::Object::New(isolate);
  auto num = [&](double v) { return v8::Number::New(isolate, v); };
  if (!DefineNative(ctx, o, "startE",
                    num(t.ToEpochTime().InMilliseconds())) ||
      !DefineNative(
          ctx, o, "onloadT",
          num(t.ToEpochTime(t.dom_content_loaded_event_end).InMilliseconds())) ||
      !DefineNative(ctx, o, "pageT", num(t.now)) ||
      !DefineNative(ctx, o, "tran",
                    num(CsiTransition(loader->GetNavigationType())))) {
    info.GetReturnValue().SetNull();
    return;
  }
  info.GetReturnValue().Set(o);
}

// ---- chrome.app (what Chrome's extensions system gives a normal page) -------

void ThrowInvocation(v8::Isolate* isolate, std::string_view signature) {
  isolate->ThrowException(v8::Exception::TypeError(
      Str(isolate, std::string("Error in invocation of ") +
                       std::string(signature) + ": ")));
}

void AppGetIsInstalled(const v8::FunctionCallbackInfo<v8::Value>& info) {
  if (info.Length() > 0) {
    return ThrowInvocation(info.GetIsolate(), "app.getIsInstalled()");
  }
  info.GetReturnValue().Set(false);
}

void AppGetDetails(const v8::FunctionCallbackInfo<v8::Value>& info) {
  if (info.Length() > 0) {
    return ThrowInvocation(info.GetIsolate(), "app.getDetails()");
  }
  info.GetReturnValue().SetNull();
}

void AppRunningState(const v8::FunctionCallbackInfo<v8::Value>& info) {
  if (info.Length() > 0) {
    return ThrowInvocation(info.GetIsolate(), "app.runningState()");
  }
  info.GetReturnValue().Set(Str(info.GetIsolate(), "cannot_run"));
}

void AppInstallState(const v8::FunctionCallbackInfo<v8::Value>& info) {
  v8::Isolate* isolate = info.GetIsolate();
  if (info.Length() > 1 ||
      (info.Length() == 1 && !info[0]->IsFunction() && !info[0]->IsUndefined() &&
       !info[0]->IsNull())) {
    return ThrowInvocation(isolate,
                           "app.installState(optional function callback)");
  }
  if (info.Length() == 0 || !info[0]->IsFunction()) {
    return;
  }
  // Chrome answers after a round trip to the browser: call back on a later
  // task, never synchronously.
  blink::WebLocalFrame* frame = blink::WebLocalFrame::FrameForCurrentContext();
  if (!frame) {
    return;
  }
  auto callback = std::make_unique<v8::Global<v8::Function>>(
      isolate, info[0].As<v8::Function>());
  auto context = std::make_unique<v8::Global<v8::Context>>(
      isolate, isolate->GetCurrentContext());
  frame->GetTaskRunner(blink::TaskType::kInternalDefault)
      ->PostTask(
          FROM_HERE,
          base::BindOnce(
              [](v8::Isolate* isolate,
                 std::unique_ptr<v8::Global<v8::Function>> callback,
                 std::unique_ptr<v8::Global<v8::Context>> context) {
                v8::HandleScope scope(isolate);
                v8::Local<v8::Context> ctx = context->Get(isolate);
                if (ctx.IsEmpty()) {
                  return;
                }
                v8::Context::Scope context_scope(ctx);
                v8::MicrotasksScope microtasks(
                    ctx, v8::MicrotasksScope::kRunMicrotasks);
                v8::Local<v8::Value> arg = Str(isolate, "not_installed");
                std::ignore = callback->Get(isolate)->Call(
                    ctx, v8::Undefined(isolate), 1, &arg);
              },
              isolate, std::move(callback), std::move(context)));
}

// A named, non-constructible native function, like Chrome's extension bindings
// (toString: "function getDetails() { [native code] }", no prototype).
v8::Local<v8::Function> NamedMethod(v8::Local<v8::Context> context,
                                    std::string_view name,
                                    v8::FunctionCallback callback) {
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  v8::Local<v8::FunctionTemplate> tmpl = v8::FunctionTemplate::New(
      isolate, callback, v8::Local<v8::Value>(), v8::Local<v8::Signature>(),
      /*length=*/0, v8::ConstructorBehavior::kThrow);
  tmpl->SetClassName(Str(isolate, name));
  v8::Local<v8::Function> fn = tmpl->GetFunction(context).ToLocalChecked();
  fn->SetName(Str(isolate, name));
  return fn;
}

v8::Local<v8::Object> StringEnum(
    v8::Local<v8::Context> context,
    std::initializer_list<std::pair<std::string_view, std::string_view>> items) {
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  v8::Local<v8::Object> o = v8::Object::New(isolate);
  for (const auto& [key, value] : items) {
    o->Set(context, Str(isolate, key), Str(isolate, value)).Check();
  }
  return o;
}

v8::Local<v8::Object> CreateApp(v8::Local<v8::Context> context) {
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  v8::Local<v8::Object> app = v8::Object::New(isolate);
  // Same key order as Chrome (alphabetical, as its bindings define them).
  app->Set(context, Str(isolate, "InstallState"),
           StringEnum(context, {{"DISABLED", "disabled"},
                                {"INSTALLED", "installed"},
                                {"NOT_INSTALLED", "not_installed"}}))
      .Check();
  app->Set(context, Str(isolate, "RunningState"),
           StringEnum(context, {{"CANNOT_RUN", "cannot_run"},
                                {"READY_TO_RUN", "ready_to_run"},
                                {"RUNNING", "running"}}))
      .Check();
  app->Set(context, Str(isolate, "getDetails"),
           NamedMethod(context, "getDetails", AppGetDetails))
      .Check();
  app->Set(context, Str(isolate, "getIsInstalled"),
           NamedMethod(context, "getIsInstalled", AppGetIsInstalled))
      .Check();
  app->Set(context, Str(isolate, "installState"),
           NamedMethod(context, "installState", AppInstallState))
      .Check();
  DefineNative(context, app, "isInstalled", v8::False(isolate));
  app->Set(context, Str(isolate, "runningState"),
           NamedMethod(context, "runningState", AppRunningState))
      .Check();
  return app;
}

}  // namespace

void InstallChromeObject(content::RenderFrame* frame,
                         v8::Local<v8::Context> context,
                         bool main_world) {
  v8::Isolate* isolate = v8::Isolate::GetCurrent();
  v8::HandleScope handle_scope(isolate);
  v8::MicrotasksScope microtasks(context,
                                 v8::MicrotasksScope::kDoNotRunMicrotasks);
  v8::Context::Scope context_scope(context);
  v8::Local<v8::Object> chrome =
      content::GetOrCreateChromeObject(isolate, context);
  // In Chrome's order (Object.keys(chrome): loadTimes, csi, app): its
  // loadTimes/csi extension first, then the extensions system adds app.
  // Anonymous, constructible native functions, as v8::Function::New makes
  // them (toString "function () { [native code] }"), like Chrome's.
  chrome->Set(context, Str(isolate, "loadTimes"),
              v8::Function::New(context, LoadTimes).ToLocalChecked())
      .Check();
  chrome->Set(context, Str(isolate, "csi"),
              v8::Function::New(context, Csi).ToLocalChecked())
      .Check();
  if (main_world) {
    chrome->Set(context, Str(isolate, "app"), CreateApp(context)).Check();
  }
}

}  // namespace airframe
