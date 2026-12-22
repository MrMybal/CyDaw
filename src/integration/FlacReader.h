#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <streambuf>

namespace cydaw::integration {

// The samples of a FLAC file, from any place in it. (The codec library's own
// reader takes the block that follows a jump for the one jumped into: what it
// gives is up to a block, a tenth of a second, too late.)
class FlacReader final {
public:
  // `bytes` outlives the reader, which moves in it as it wants. `frames`: how
  // long the file is known to be.
  static std::unique_ptr<FlacReader> open(std::streambuf &bytes,
                                          std::uint64_t frames);
  ~FlacReader();

  // `count` frames of `channels` channels from `first`; silence after the
  // end. False when the file cannot be read there.
  bool read(std::uint64_t first, float *const *out, std::size_t channels,
            std::size_t count);

private:
  struct Decoder;
  explicit FlacReader(std::unique_ptr<Decoder> decoder);
  std::unique_ptr<Decoder> decoder_;
};
} // namespace cydaw::integration
