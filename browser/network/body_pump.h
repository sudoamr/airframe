#ifndef AIRSIDE_BROWSER_NETWORK_BODY_PUMP_H_
#define AIRSIDE_BROWSER_NETWORK_BODY_PUMP_H_

#include <memory>
#include <string>

#include "base/containers/span.h"
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "mojo/public/cpp/system/data_pipe.h"
#include "mojo/public/cpp/system/simple_watcher.h"

namespace mojo {
class DataPipeProducer;
}  // namespace mojo

namespace airframe {

// A data pipe's bytes into another, as fast as the reader takes them
// (never more held than a pipe's worth), each chunk shown to `tap` on the
// way. `prefix` goes first. `done` comes once both ends are finished (the
// source closed and everything written, or the reader gone).
class BodyPump {
 public:
  using Tap = base::RepeatingCallback<void(base::span<const uint8_t> chunk)>;

  BodyPump(mojo::ScopedDataPipeConsumerHandle source,
           mojo::ScopedDataPipeProducerHandle dest,
           std::string prefix,
           Tap tap,
           base::OnceClosure done);
  BodyPump(const BodyPump&) = delete;
  BodyPump& operator=(const BodyPump&) = delete;
  ~BodyPump();

 private:
  void OnReadable(MojoResult result);
  void OnWritable(MojoResult result);
  void Pump();
  void Finish();

  mojo::ScopedDataPipeConsumerHandle source_;
  mojo::ScopedDataPipeProducerHandle dest_;
  std::string prefix_;
  size_t prefix_written_ = 0;
  Tap tap_;
  base::OnceClosure done_;
  mojo::SimpleWatcher source_watcher_;
  mojo::SimpleWatcher dest_watcher_;
  base::WeakPtrFactory<BodyPump> weak_factory_{this};
};

// A whole body read from a pipe, up to `limit` bytes: `done` gets it, and
// whether the pipe had more (then the source is handed back, unread past
// `limit`).
class BodyReader {
 public:
  using Done = base::OnceCallback<void(std::string body,
                                       mojo::ScopedDataPipeConsumerHandle rest)>;

  BodyReader(mojo::ScopedDataPipeConsumerHandle source,
             size_t limit,
             Done done);
  BodyReader(const BodyReader&) = delete;
  BodyReader& operator=(const BodyReader&) = delete;
  ~BodyReader();

 private:
  void OnReadable(MojoResult result);

  mojo::ScopedDataPipeConsumerHandle source_;
  size_t limit_;
  std::string body_;
  Done done_;
  mojo::SimpleWatcher watcher_;
};

// A new pipe with `body` in it (written as it's read); its consumer.
// Null on failure.
mojo::ScopedDataPipeConsumerHandle PipeWith(std::string body);

// The pipe size the network service uses for bodies.
uint32_t BodyPipeSize();

}  // namespace airframe

#endif  // AIRSIDE_BROWSER_NETWORK_BODY_PUMP_H_
