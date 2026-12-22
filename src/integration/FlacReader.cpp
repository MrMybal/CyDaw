#include "FlacReader.h"
#include <algorithm>
#include <choc/audio/choc_AudioFileFormat_FLAC.h>
#include <cmath>
#include <ios>
#include <vector>

namespace cydaw::integration {
namespace flac = choc::audio::flac;

struct FlacReader::Decoder {
  std::streambuf &bytes;
  std::uint64_t frames;
  flac::FLAC__StreamDecoder *codec{flac::FLAC__stream_decoder_new()};
  std::streamoff length{};
  std::streamoff at{};
  double scale{};
  // The block decoded last: where it starts, one channel after the other.
  std::uint64_t start{};
  std::size_t held{};
  std::size_t channels{};
  std::vector<std::int32_t> samples;

  Decoder(std::streambuf &from, std::uint64_t known)
      : bytes(from), frames(known) {}
  ~Decoder() {
    if (codec)
      flac::FLAC__stream_decoder_delete(codec);
  }
  static Decoder &of(void *client) { return *static_cast<Decoder *>(client); }

  bool open() {
    length = bytes.pubseekoff(0, std::ios_base::end, std::ios_base::in);
    if (!codec || length <= 0 || !seek(0))
      return false;
    const auto read = [](const flac::FLAC__StreamDecoder *, flac::FLAC__byte *to,
                         std::size_t *count, void *client) {
      auto &self = of(client);
      const auto got = self.bytes.sgetn(reinterpret_cast<char *>(to),
                                        std::streamsize(*count));
      *count = std::size_t(std::max<std::streamsize>(0, got));
      self.at += std::streamoff(*count);
      return *count > 0 ? flac::FLAC__STREAM_DECODER_READ_STATUS_CONTINUE
                        : flac::FLAC__STREAM_DECODER_READ_STATUS_END_OF_STREAM;
    };
    const auto move = [](const flac::FLAC__StreamDecoder *,
                         flac::FLAC__uint64 to, void *client) {
      return of(client).seek(std::streamoff(to))
                 ? flac::FLAC__STREAM_DECODER_SEEK_STATUS_OK
                 : flac::FLAC__STREAM_DECODER_SEEK_STATUS_ERROR;
    };
    const auto tell = [](const flac::FLAC__StreamDecoder *,
                         flac::FLAC__uint64 *where, void *client) {
      *where = flac::FLAC__uint64(of(client).at);
      return flac::FLAC__STREAM_DECODER_TELL_STATUS_OK;
    };
    const auto size = [](const flac::FLAC__StreamDecoder *,
                         flac::FLAC__uint64 *bytes, void *client) {
      *bytes = flac::FLAC__uint64(of(client).length);
      return flac::FLAC__STREAM_DECODER_LENGTH_STATUS_OK;
    };
    const auto ended = [](const flac::FLAC__StreamDecoder *,
                          void *client) -> flac::FLAC__bool {
      return of(client).at >= of(client).length;
    };
    const auto decoded = [](const flac::FLAC__StreamDecoder *,
                            const flac::FLAC__Frame *frame,
                            const flac::FLAC__int32 *const *from,
                            void *client) {
      of(client).keep(*frame, from);
      return flac::FLAC__STREAM_DECODER_WRITE_STATUS_CONTINUE;
    };
    const auto described = [](const flac::FLAC__StreamDecoder *,
                              const flac::FLAC__StreamMetadata *, void *) {};
    // A damaged block is skipped; what follows is read.
    const auto damaged = [](const flac::FLAC__StreamDecoder *,
                            flac::FLAC__StreamDecoderErrorStatus, void *) {};
    return flac::FLAC__stream_decoder_init_stream(
               codec, read, move, tell, size, ended, decoded, described,
               damaged, this) == flac::FLAC__STREAM_DECODER_INIT_STATUS_OK &&
           flac::FLAC__stream_decoder_process_until_end_of_metadata(codec);
  }
  bool seek(std::streamoff to) {
    if (bytes.pubseekpos(to, std::ios_base::in) != std::streampos(to))
      return false;
    at = to;
    return true;
  }
  // A block, or the end of the one jumped into: it says itself where it is.
  void keep(const flac::FLAC__Frame &frame,
            const flac::FLAC__int32 *const *from) {
    start = frame.header.number.sample_number;
    held = frame.header.blocksize;
    channels = frame.header.channels;
    scale = std::ldexp(1.0, 1 - int(frame.header.bits_per_sample));
    if (samples.size() < held * channels)
      samples.resize(held * channels);
    for (std::size_t ch = 0; ch < channels; ++ch)
      std::copy_n(from[ch], held, samples.data() + ch * held);
  }
  [[nodiscard]] bool holds(std::uint64_t frame) const {
    return frame >= start && frame - start < held;
  }
  // The block with this frame in it.
  bool reach(std::uint64_t frame) {
    const bool follows = held > 0 && frame == start + held;
    held = 0;
    if (!follows) {
      if (!flac::FLAC__stream_decoder_seek_absolute(codec, frame)) {
        (void)flac::FLAC__stream_decoder_flush(codec);
        held = 0;
        return false;
      }
      if (holds(frame))
        return true;
    }
    while (!holds(frame)) {
      if (held > 0 && start > frame)
        return false; // damaged there
      held = 0;
      if (!flac::FLAC__stream_decoder_process_single(codec) ||
          flac::FLAC__stream_decoder_get_state(codec) >=
              flac::FLAC__STREAM_DECODER_END_OF_STREAM)
        return holds(frame);
    }
    return true;
  }
};

FlacReader::FlacReader(std::unique_ptr<Decoder> decoder)
    : decoder_(std::move(decoder)) {}
FlacReader::~FlacReader() = default;

std::unique_ptr<FlacReader> FlacReader::open(std::streambuf &bytes,
                                             std::uint64_t frames) {
  auto decoder = std::make_unique<Decoder>(bytes, frames);
  if (!decoder->open())
    return {};
  return std::unique_ptr<FlacReader>(new FlacReader(std::move(decoder)));
}

bool FlacReader::read(std::uint64_t first, float *const *out,
                      std::size_t channels, std::size_t count) {
  auto &d = *decoder_;
  for (std::size_t done = 0; done < count;) {
    const auto frame = first + done;
    if (frame >= d.frames) {
      for (std::size_t ch = 0; ch < channels; ++ch)
        std::fill_n(out[ch] + done, count - done, 0.f);
      return true;
    }
    if (!d.holds(frame) && !d.reach(frame))
      return false;
    const auto from = std::size_t(frame - d.start);
    const auto n = std::min(count - done, d.held - from);
    for (std::size_t ch = 0; ch < channels; ++ch) {
      if (ch >= d.channels) {
        std::fill_n(out[ch] + done, n, 0.f);
        continue;
      }
      const auto *source = d.samples.data() + ch * d.held + from;
      for (std::size_t i = 0; i < n; ++i)
        out[ch][done + i] = float(source[i] * d.scale);
    }
    done += n;
  }
  return true;
}
} // namespace cydaw::integration
