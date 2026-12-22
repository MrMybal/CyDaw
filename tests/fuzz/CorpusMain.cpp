// Runs a fuzzer's reader without libFuzzer: every file of its corpus, then
// changed copies of them, the same ones each time. A crash fails the test;
// the input it was on is written beside the log to be read again.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size);

namespace {

using Bytes = std::vector<std::uint8_t>;

std::uint64_t state = 0x9e3779b97f4a7c15ull;
std::uint64_t next()
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}
std::size_t below(const std::size_t end) { return end == 0 ? 0 : static_cast<std::size_t>(next() % end); }

Bytes changed(Bytes bytes, const std::vector<Bytes>& corpus)
{
    for (auto times = 1 + below(6); times > 0 && !bytes.empty(); --times) {
        const auto at = below(bytes.size());
        switch (below(7)) {
        case 0: bytes[at] = static_cast<std::uint8_t>(next()); break;
        case 1: bytes[at] ^= static_cast<std::uint8_t>(1u << below(8)); break;
        // Lengths and counts: the values that overflow.
        case 2:
            for (std::size_t i = 0; i < 4 && at + i < bytes.size(); ++i)
                bytes[at + i] = below(2) == 0 ? 0xff : 0x7f;
            break;
        case 3: bytes.resize(at); break;
        case 4: bytes.erase(bytes.begin() + static_cast<std::ptrdiff_t>(at),
                            bytes.begin() + static_cast<std::ptrdiff_t>(at + below(bytes.size() - at)));
            break;
        case 5: {
            const Bytes piece(bytes.begin() + static_cast<std::ptrdiff_t>(at),
                              bytes.begin() + static_cast<std::ptrdiff_t>(at + below(std::min<std::size_t>(64, bytes.size() - at))));
            for (auto copies = below(16); copies > 0; --copies)
                bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(at), piece.begin(), piece.end());
            break;
        }
        default: {
            const auto& other = corpus[below(corpus.size())];
            const auto from = below(other.size());
            bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(at), other.begin() + static_cast<std::ptrdiff_t>(from),
                         other.begin() + static_cast<std::ptrdiff_t>(from + below(std::min<std::size_t>(256, other.size() - from))));
            break;
        }
        }
    }
    return bytes;
}

void run(const Bytes& bytes)
{
    {
        std::ofstream last("last-fuzz-input.bin", std::ios::binary | std::ios::trunc);
        last.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    try {
        (void) LLVMFuzzerTestOneInput(bytes.data(), bytes.size());
    } catch (const std::exception& error) {
        std::cerr << "an exception left the reader: " << error.what() << "\nthe input is "
                  << std::filesystem::absolute("last-fuzz-input.bin").string() << std::endl;
        std::exit(1);
    }
}

} // namespace

int main(const int argc, char** argv)
{
    if (argc < 2) {
        std::cerr << "usage: " << argv[0] << " <corpus folder or file> [changed copies]\n";
        return 2;
    }
    std::vector<std::filesystem::path> files;
    if (std::filesystem::is_directory(argv[1])) {
        for (const auto& entry : std::filesystem::directory_iterator(argv[1]))
            if (entry.is_regular_file())
                files.push_back(entry.path());
    } else {
        files.emplace_back(argv[1]);
    }
    std::sort(files.begin(), files.end());
    std::vector<Bytes> corpus;
    for (const auto& file : files) {
        std::ifstream input(file, std::ios::binary);
        corpus.emplace_back(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
        if (corpus.back().empty())
            corpus.pop_back();
    }
    if (corpus.empty()) {
        std::cerr << "no corpus in " << argv[1] << '\n';
        return 2;
    }
    // In a folder of this program's own, whichever test runs beside it.
    const auto folder = std::filesystem::temp_directory_path() / std::filesystem::path(argv[0]).stem();
    std::filesystem::create_directories(folder);
    std::filesystem::current_path(folder);
    for (const auto& bytes : corpus)
        run(bytes);
    const auto wanted = argc > 2 ? std::atol(argv[2]) : 4'000L;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(argc > 2 ? 86'400 : 20);
    auto copies = 0L;
    for (; copies < wanted && std::chrono::steady_clock::now() < end; ++copies)
        run(changed(corpus[below(corpus.size())], corpus));
    std::cout << corpus.size() << " file(s) and " << copies << " changed copies read\n";
    std::error_code ignored;
    std::filesystem::remove("last-fuzz-input.bin", ignored);
    return 0;
}
