#include <cydaw/base/Compression.h>
#include <iostream>
#include <stdexcept>
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include <miniz/miniz.h>
using namespace cydaw::base;
void require(bool value, const char *message) {
  if (!value)
    throw std::runtime_error(message);
}
int main() {
  try {
    auto expected =
        Text::repeatedString("CyDaw standard compressed model rows.\n", 2048);
    struct Fixture {
      const char *encoded;
      InflateStream::Format format;
    };
    Fixture fixtures[] = {
        {"eJztyrENgCAQAMDeKZjAJXAR4tOpGDAhbu8YNnf15XcrM42nXFF6pL2dd69j1Ehni3qk3"
         "uZYl2xZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlm"
         "VZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmV"
         "ZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZ"
         "lmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZlmVZl"
         "mVZlmVZlmVZlmVZlmVZlmVZlmVZlmX9vD5iqZaC",
         InflateStream::zlibFormat},
        {"H4sIAAAAAAACCu3KsQ2AIBAAwN4pmMAlcBHi06kYMCFu7xg2d/"
         "XldyszjadcUXqkvZ13r2PUSGeLeqTe5liXbFmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVm"
         "WZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmW"
         "ZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZ"
         "VmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZV"
         "mWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZVmWZf28PqOLdos"
         "AMAEA",
         InflateStream::gzipFormat},
        {"7cqxDYAgEADA3imYwCVwEeLTqRgwIW7vGDZ39eV3KzONp1xReqS9nXevY9RIZ4t6pN7mW"
         "JdsWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZ"
         "ZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZ"
         "lWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZl"
         "WZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlWZZlW"
         "ZZlWZZlWZZlWZZlWZZlWZZlWZZl/bw+",
         InflateStream::deflateFormat},
    };
    for (auto fixture : fixtures) {
      MemoryBlock compressed;
      require(compressed.fromBase64Encoding(fixture.encoded),
              "external fixture base64");
      for (int quantum : {1, 17, 4096, 16384}) {
        MemoryInputStream source(compressed, false);
        InflateStream decoder(&source, false, fixture.format);
        MemoryOutputStream result;
        std::vector<char> buffer(quantum);
        for (;;) {
          int n = decoder.read(buffer.data(), quantum);
          if (n <= 0)
            break;
          result.write(buffer.data(), std::size_t(n));
        }
        require(
            decoder.getStatus().wasOk() && decoder.isExhausted() &&
                result.toString() == expected,
            "standard Python/zlib fixture decodes with every output quantum");
        require(decoder.setPosition(10), "compressed stream rewind");
        std::array<char, 20> section{};
        require(decoder.read(section.data(), 20) == 20 &&
                    Text::fromUTF8(section.data(), 20) ==
                        expected.substring(10, 30),
                "seek reads the correct decompressed region");
      }
      if (fixture.format != InflateStream::deflateFormat) {
        auto *bytes = static_cast<unsigned char *>(compressed.getData());
        bytes[compressed.getSize() - 1] ^= 0x55;
        MemoryInputStream source(compressed, false);
        InflateStream decoder(&source, false, fixture.format);
        MemoryBlock output;
        decoder.readIntoMemoryBlock(output, expected.getNumBytesAsUTF8() + 1);
        require(decoder.getStatus().failed(),
                "corrupt trailer/checksum rejected");
      }
    }
    {
      // Found by the import fuzzer: 260 bytes whose table of codes is
      // incomplete, and gave bytes for ever.
      MemoryBlock compressed;
      require(compressed.fromBase64Encoding(
                  "H4sIAAAAAAACCmQAAACCMAyHX2XZA1hnPI4Rgx6Mfy4a7xNKXByb2QbBt3dDIO"
                  "H2a/v1a8rzvuBNVHJrAAAAEwD/UQMHoSAA/1gEBAIYCAABAAf/VHJrAAAAKQD/"
                  "AwRMRU5HVEgAAJE8ZIFwPFqBcDwAALEHAOEAQEAA8AN+0aRD55U1GWWrNc0F3z"
                  "01BmtI4VAGBgABAAIBAAtUcmsAAAATAP9RAwehIAD/WAQEAhgIAP8vAE1UcmsA"
                  "AAApAP8DBExFTkdUSAAAkTxkgXA8WoFwPAAAsQdAAOEAQADwA35/98cmzrRST2"
                  "a22Q7icQgjCwsBLNww/wLjn+IHM8OOHxcBAAA="),
              "fuzzer's input");
      MemoryInputStream source(compressed, false);
      InflateStream decoder(&source, false, InflateStream::gzipFormat);
      MemoryOutputStream result;
      result.writeFromInputStream(decoder, 64 * 1024 * 1024);
      require(decoder.getStatus().failed() && result.getDataSize() < 1024 * 1024,
              "an endless stream is refused");
      // What compresses best still opens.
      const std::vector<unsigned char> zeros(32 * 1024 * 1024);
      std::vector<unsigned char> packed(1024 * 1024);
      auto size = mz_ulong(packed.size());
      require(mz_compress2(packed.data(), &size, zeros.data(),
                           mz_ulong(zeros.size()), 9) == MZ_OK,
              "zeros compressed");
      MemoryInputStream zerosSource(packed.data(), size);
      InflateStream zerosDecoder(&zerosSource, false,
                                 InflateStream::zlibFormat);
      MemoryOutputStream whole;
      whole.writeFromInputStream(zerosDecoder);
      require(zerosDecoder.getStatus().wasOk() &&
                  whole.getDataSize() == zeros.size(),
              "32 MiB of zeros open");
      std::cout << "Zeros compressed " << zeros.size() / size << " times\n";
    }
    std::cout << "Standard zlib/gzip/raw fixtures, chunk boundaries, rewind "
                 "and corruption passed without JUCE\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
