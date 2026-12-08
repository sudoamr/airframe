#include "airside/browser/network/body_pump.h"

#include <algorithm>
#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/strings/string_view_util.h"
#include "base/task/sequenced_task_runner.h"
#include "mojo/public/cpp/system/data_pipe_producer.h"
#include "mojo/public/cpp/system/string_data_source.h"
#include "services/network/public/cpp/loading_params.h"

namespace airframe {

uint32_t BodyPipeSize() {
  return network::GetDataPipeDefaultAllocationSize(
      network::DataPipeAllocationSize::kLargerSizeIfPossible);
}

// ---- BodyPump ----------------------------------------------------------------

BodyPump::BodyPump(mojo::ScopedDataPipeConsumerHandle source,
                   mojo::ScopedDataPipeProducerHandle dest,
                   std::string prefix,
                   Tap tap,
                   base::OnceClosure done)
    : source_(std::move(source)),
      dest_(std::move(dest)),
      prefix_(std::move(prefix)),
      tap_(std::move(tap)),
      done_(std::move(done)),
      source_watcher_(FROM_HERE, mojo::SimpleWatcher::ArmingPolicy::MANUAL),
      dest_watcher_(FROM_HERE, mojo::SimpleWatcher::ArmingPolicy::MANUAL) {
  if (source_.is_valid()) {
    source_watcher_.Watch(
        source_.get(), MOJO_HANDLE_SIGNAL_READABLE | MOJO_HANDLE_SIGNAL_PEER_CLOSED,
        base::BindRepeating(&BodyPump::OnReadable, base::Unretained(this)));
  }
  dest_watcher_.Watch(
      dest_.get(), MOJO_HANDLE_SIGNAL_WRITABLE | MOJO_HANDLE_SIGNAL_PEER_CLOSED,
      base::BindRepeating(&BodyPump::OnWritable, base::Unretained(this)));
  // Not from inside the constructor: `done` may delete us.
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&BodyPump::Pump, weak_factory_.GetWeakPtr()));
}

BodyPump::~BodyPump() = default;

void BodyPump::OnReadable(MojoResult result) {
  Pump();
}

void BodyPump::OnWritable(MojoResult result) {
  Pump();
}

void BodyPump::Pump() {
  // The prefix first.
  while (prefix_written_ < prefix_.size()) {
    size_t written = 0;
    const MojoResult result = dest_->WriteData(
        base::as_byte_span(prefix_).subspan(prefix_written_),
        MOJO_WRITE_DATA_FLAG_NONE, written);
    if (result == MOJO_RESULT_SHOULD_WAIT) {
      dest_watcher_.ArmOrNotify();
      return;
    }
    if (result != MOJO_RESULT_OK) {
      Finish();  // the reader went
      return;
    }
    prefix_written_ += written;
  }
  if (!source_.is_valid()) {
    Finish();
    return;
  }
  while (true) {
    base::span<const uint8_t> in;
    MojoResult result = source_->BeginReadData(MOJO_BEGIN_READ_DATA_FLAG_NONE, in);
    if (result == MOJO_RESULT_SHOULD_WAIT) {
      source_watcher_.ArmOrNotify();
      return;
    }
    if (result != MOJO_RESULT_OK) {
      Finish();  // the source closed: all of it went
      return;
    }
    size_t written = 0;
    result = dest_->WriteData(in, MOJO_WRITE_DATA_FLAG_NONE, written);
    if (result == MOJO_RESULT_SHOULD_WAIT) {
      source_->EndReadData(0);
      dest_watcher_.ArmOrNotify();
      return;
    }
    if (result != MOJO_RESULT_OK) {
      source_->EndReadData(0);
      Finish();  // the reader went
      return;
    }
    if (tap_) {
      tap_.Run(in.first(written));
    }
    source_->EndReadData(written);
  }
}

void BodyPump::Finish() {
  source_watcher_.Cancel();
  dest_watcher_.Cancel();
  source_.reset();
  dest_.reset();
  if (done_) {
    std::move(done_).Run();  // may delete us
  }
}

// ---- BodyReader --------------------------------------------------------------

BodyReader::BodyReader(mojo::ScopedDataPipeConsumerHandle source,
                       size_t limit,
                       Done done)
    : source_(std::move(source)),
      limit_(limit),
      done_(std::move(done)),
      watcher_(FROM_HERE, mojo::SimpleWatcher::ArmingPolicy::AUTOMATIC) {
  watcher_.Watch(source_.get(),
                 MOJO_HANDLE_SIGNAL_READABLE | MOJO_HANDLE_SIGNAL_PEER_CLOSED,
                 base::BindRepeating(&BodyReader::OnReadable,
                                     base::Unretained(this)));
}

BodyReader::~BodyReader() = default;

void BodyReader::OnReadable(MojoResult) {
  while (true) {
    base::span<const uint8_t> in;
    const MojoResult result =
        source_->BeginReadData(MOJO_BEGIN_READ_DATA_FLAG_NONE, in);
    if (result == MOJO_RESULT_SHOULD_WAIT) {
      return;
    }
    if (result != MOJO_RESULT_OK) {
      watcher_.Cancel();
      source_.reset();
      std::move(done_).Run(std::move(body_), {});  // may delete us
      return;
    }
    const size_t take = std::min(in.size(), limit_ - body_.size());
    body_.append(base::as_string_view(in.first(take)));
    source_->EndReadData(take);
    if (body_.size() >= limit_) {
      // Too big: the rest stays in the pipe for whoever gets it.
      watcher_.Cancel();
      std::move(done_).Run(std::move(body_), std::move(source_));
      return;
    }
  }
}

// ---- PipeWith ------------------------------------------------------------------

mojo::ScopedDataPipeConsumerHandle PipeWith(std::string body) {
  mojo::ScopedDataPipeProducerHandle producer;
  mojo::ScopedDataPipeConsumerHandle consumer;
  if (mojo::CreateDataPipe(BodyPipeSize(), producer, consumer) !=
      MOJO_RESULT_OK) {
    return {};
  }
  auto owned = std::make_unique<std::string>(std::move(body));
  const base::span<const char> data(*owned);
  auto writer = std::make_unique<mojo::DataPipeProducer>(std::move(producer));
  mojo::DataPipeProducer* raw = writer.get();
  raw->Write(std::make_unique<mojo::StringDataSource>(
                 data, mojo::StringDataSource::AsyncWritingMode::
                           STRING_STAYS_VALID_UNTIL_COMPLETION),
             base::BindOnce([](std::unique_ptr<mojo::DataPipeProducer>,
                               std::unique_ptr<std::string>, MojoResult) {},
                            std::move(writer), std::move(owned)));
  return consumer;
}

}  // namespace airframe
