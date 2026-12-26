#include <cydaw/base/Image.h>
#include <cydaw/base/PathTrust.h>
#include "../src/app/NativeDspRuntime.h"
#include <cydaw/base/Properties.h>
#include <cydaw/base/Value.h>
#include <cydaw/document/ModuleInterface.h>
#include <cydaw/document/NativeGraphState.h>
#include <cydaw/document/ProjectRecovery.h>
#include <iostream>
#include <stdexcept>
using namespace cydaw::base;
void require(bool pass, const char *text) {
  if (!pass)
    throw std::runtime_error(text);
}
int main() {
  try {
#ifdef _WIN32
    auto crossVolume=File("D:/CyDaw-test/clip.wav").getRelativePathFrom(File("C:/CyDaw-test/project"));
    require(crossVolume==File("D:/CyDaw-test/clip.wav").getFullPathName(),"cross-volume project assets retain absolute paths");
#endif
    Image pixels(2,2);pixels.setPixelAt(0,0,Colour::fromRGBA(255,0,0,128));pixels.setPixelAt(1,0,Colour::fromRGBA(0,255,0,255));
    MemoryOutputStream png;require(pixels.writePng(png),"native PNG encoding");
    auto image=Image::decode(png.getData(),png.getDataSize());
    require(image.isValid()&&image.getWidth()==2&&image.getPixelAt(0,0)==pixels.getPixelAt(0,0)&&image.getPixelAt(1,0)==pixels.getPixelAt(1,0),"PNG roundtrip preserves RGBA channels and alpha");
    auto thumbnail=image.rescaled(8,8);require(thumbnail.isValid()&&thumbnail.getWidth()==8&&thumbnail.getHeight()==8,"native image resizing");
    require(!Image::decode("bad",3).isValid(),"invalid images are rejected");

    Text words = Text::fromUTF8("Fran\xc3\xa7"
                                "ais \xf0\x9f\x8e\xac");
    require(words.length() == 10, "UTF-8 codepoints");
    require(words.substring(4, 5) == Text::fromUTF8("\xc3\xa7"),
            "UTF-8 slicing");
    require(Text(words.toWideString().c_str()) == words, "UTF-16/32 roundtrip");
    auto tokens = TextList::fromTokens("one \"two three\" four", true);
    require(tokens.size() == 3 && tokens[1].unquoted() == "two three",
            "quoted launch arguments");
    Value original;
    require(JSON::parse("{\"id\":9223372036854775807,\"name\":\"é🎬\","
                        "\"values\":[true,null,-1,0.125]}",
                        original)
                .wasOk(),
            "JSON fixture");
    require(int64(original.getProperty("id")) == INT64_MAX,
            "64-bit identity preserved");
    auto clone = original.clone();
    clone.getDynamicObject()->setProperty("name", "changed");
    require(original.getProperty("name").toString() !=
                clone.getProperty("name").toString(),
            "deep document clone");
    auto serialized = JSON::toString(original, true);
    require(JSON::parse(serialized).getProperty("name").toString() ==
                original.getProperty("name").toString(),
            "Unicode serialization");
    Value unchanged = original;
    require(JSON::parse("{broken", unchanged).failed() &&
                unchanged.getDynamicObject() == original.getDynamicObject(),
            "invalid JSON retains destination");
    // Each number as its own kind; the last of two values of one name, where
    // the first was; as deep as documents go, and no deeper.
    const Value read = JSON::parse("{\"b\":[],\"n\":[2147483647,2147483648,-2147483649,18446744073709551615,-0,1.0,1e3],"
                                   "\"b\":[1,[2,{\"c\":3}]],\"e\":{},\"s\":\"\\u00e9\\n\"}");
    const auto& numbers = read["n"];
    require(numbers.size() == 7 && numbers[0].isInt() && numbers[1].isInt64() && numbers[2].isInt64() && numbers[3].isInt64() &&
                uint64(numbers[3]) == UINT64_MAX && numbers[4].isInt() && numbers[5].isDouble() && numbers[6].isDouble(),
            "numbers keep their kind");
    require(JSON::toString(read, true) ==
                Text::fromUTF8("{\"b\":[1,[2,{\"c\":3}]],\"n\":[2147483647,2147483648,-2147483649,18446744073709551615,0,1.0,1000.0],"
                               "\"e\":{},\"s\":\"\xc3\xa9\\n\"}"),
            "a document written as it was read, in its order");
    const auto nested = [](const int depth) {
        return Text::repeatedString("[", depth) + "1" + Text::repeatedString("]", depth);
    };
    Value deep;
    require(JSON::parse(nested(256), deep).wasOk() && JSON::toString(deep, true) == nested(256), "as deep as documents go");
    require(JSON::parse(nested(257), deep).failed() && deep.isArray(), "no deeper, the destination left as it was");
    require(JSON::parse("[1e999]", deep).failed() && JSON::parse("[1] 2", deep).failed() && JSON::parse("", deep).failed(),
            "what is no document is refused");
    // Base64, on one line or on several.
    MemoryBlock packed;
    require(packed.fromBase64Encoding("AAEC/v8=") && packed.getSize() == 5 && packed.toBase64Encoding() == "AAEC/v8=" &&
                packed.fromBase64Encoding(" AA\r\nEC\t/v8= ") && packed.getSize() == 5 && packed.fromBase64Encoding("") && packed.isEmpty(),
            "base64 read back");
    require(packed.fromBase64Encoding("AAEC") && !packed.fromBase64Encoding("AAE") && !packed.fromBase64Encoding("AA=C") &&
                !packed.fromBase64Encoding("AA==AAEC") && !packed.fromBase64Encoding("A*EC") && !packed.fromBase64Encoding("\xc3\xa9""AA") &&
                packed.getSize() == 3,
            "what is no base64 is refused, the block left as it was");
    cydaw::engine::NativeDspGraph graph;
    graph.outputNodeId = 3;
    graph.nodes.push_back({1, cydaw::engine::NativeDspNodeKind::input, {}});
    graph.nodes.push_back({2, cydaw::engine::NativeDspNodeKind::gain, {}});
    graph.nodes.back().parameters.gainDb = -6;
    graph.nodes.push_back({3, cydaw::engine::NativeDspNodeKind::output, {}});
    graph.connections = {{1, 2, 0, 0}, {2, 3, 0, 0}};
    struct TestBuffer{std::array<std::array<float,16>,2> audio{};std::array<float*,2> pointers{audio[0].data(),audio[1].data()};float*const* getArrayOfWritePointers(){return pointers.data();}int getNumChannels()const{return 2;}int getNumSamples()const{return 16;}}signal;
  for(auto& ch:signal.audio)ch.fill(0.5f);cydaw::app::NativeDspRuntime runtime;require(runtime.setGraph(graph).wasOk()&&runtime.process(signal,0,16),"actual desktop DSP adapter processes without JUCE");require(std::abs(signal.audio[0][0]-0.2505936f)<1e-5f,"actual native graph gain");
  auto state = cydaw::document::serialiseNativeDspGraphState(graph);
    Text error;
    auto restored = cydaw::document::restoreNativeDspGraphState(
        JSON::parse(JSON::toString(state, true)), error);
    require(bool(restored) && error.isEmpty() && restored->nodes.size() == 3 &&
                restored->nodes[1].parameters.gainDb == -6,
            "actual DSP graph document roundtrip without JUCE");
    state.getDynamicObject()->setProperty(
        "outputNode", 99); // A malformed graph must be rejected independently
                           // of JSON validity.
    auto invalid = state.clone();
    invalid.getDynamicObject()->setProperty("nodes", Array<Value>{});
    require(!cydaw::document::restoreNativeDspGraphState(invalid, error),
            "invalid graph rejected");
    cydaw::app::ModuleInterfaceState surface;
    surface.designed = true;
    surface.windowWidth = 960;
    surface.windowHeight = 540;
    cydaw::app::ModulePublishedParameter knob;
    knob.key = "gain.db";
    knob.label = "Gain";
    knob.minimum = -24;
    knob.maximum = 24;
    knob.value = -6;
    knob.defaultValue = 0;
    surface.parameters.push_back(knob);
    auto surfaceJson = cydaw::app::serialiseModuleInterface(surface);
    auto restoredSurface = cydaw::app::restoreModuleInterface(
        JSON::parse(JSON::toString(surfaceJson)));
    require(restoredSurface.designed && restoredSurface.windowWidth == 960 &&
                restoredSurface.parameters.size() == 1 &&
                restoredSurface.parameters[0].value == -6,
            "actual plugin interface document without JUCE");
    Text appended="clip-";appended+=12;appended+=char32_t(0xe9);require(appended==Text::fromUTF8("clip-12\xc3\xa9"),"numeric and Unicode append remain distinct");
  auto longLines=Text::repeatedString("example\n",10000);require(longLines.replace("\n","\r\n").getNumBytesAsUTF8()==90000,"large multiline text replacement");
  auto file = File::createTempFile(".cydaw-test");
    auto *projectObject = new Object;
    Value project(projectObject);
    projectObject->setProperty("format", "CyDAW Project");
    projectObject->setProperty("version", 36);
    projectObject->setProperty("name", words);
    projectObject->setProperty("id", int64(INT64_MAX));
    auto recovery = cydaw::document::ProjectRecovery::makeRecoveryDocument(
        project, file, Time(1234567890123));
    require(cydaw::document::ProjectRecovery::writeDocumentAtomically(file,
                                                                      recovery)
                .wasOk(),
            "atomic project save without JUCE");
    Value loaded;
    require(
        cydaw::document::ProjectRecovery::readDocument(file, loaded).wasOk(),
        "actual project load without JUCE");
    require(loaded.getProperty("name").toString() == words &&
                int64(loaded.getProperty("id")) == INT64_MAX,
            "project text and identities preserved");
    require(cydaw::document::ProjectRecovery::recoveryTimestamp(loaded)
                    .toMilliseconds() == 1234567890123,
            "recovery timestamp");
    MemoryBlock block("hello", 5), decoded;
    require(decoded.fromBase64Encoding(block.toBase64Encoding()) &&
                decoded == block,
            "binary state base64");
    require(!decoded.fromBase64Encoding("@@@=") && decoded == block,
            "invalid binary leaves prior state intact");
    auto settings = file.withFileExtension(".settings");
    require(settings.replaceWithText(
                "<PROPERTIES><VALUE name=\"title\" val=\"Fran&#231;ais &amp; "
                "clips\"/><VALUE name=\"device\"><DEVICESETUP "
                "rate=\"48000\"/></VALUE></PROPERTIES>"),
            "legacy settings fixture");
    {
      PropertiesFile preferences(settings, {});
      require(preferences.getValue("title") == Text::fromUTF8("Fran\xc3\xa7"
                                                              "ais & clips"),
              "legacy XML preferences and entities");
      require(XmlDocument::parse(preferences.getValue("device"))
                      ->getIntAttribute("rate") == 48000,
              "nested legacy device preferences");
      preferences.setValue("language", "fr");
      preferences.setValue("Language", "English");
      require(preferences.getValue("language") == "fr",
              "preference keys retain their case-sensitive identity");
      preferences.setValue("enabled", true);
      require(preferences.saveIfNeeded(), "atomic preferences save");
    }
    {
      PropertiesFile preferences(settings, {});
      require(preferences.getValue("language") == "fr" &&
                  preferences.getBoolValue("enabled"),
              "preferences reload");
    }
    require(settings.deleteFile(), "remove private settings");
    {
      // A whole file replaced in one step: the old one stays when it fails.
      const auto folder = File::createTempFile("-atomic");
      require(folder.createDirectory().wasOk(), "atomic writes fixture");
      const auto target = folder.getChildFile("Session.cyfoundry");
      require(target.replaceWithText("first") &&
                  target.loadFileAsString() == "first",
              "a new file is written whole");
      require(target.replaceWithText("second, longer") &&
                  target.loadFileAsString() == "second, longer",
              "an old file is replaced whole");
      require(target.replaceWithData(nullptr, 0) && target.existsAsFile() &&
                  target.getSize() == 0,
              "an empty file is a content too");
      require(target.replaceWithText("kept"), "the content to keep");
#if defined(_WIN32)
      {
        // Held open by a reader that lets nobody replace it.
        const auto reader = target.createInputStream();
        require(reader != nullptr, "a reader on the old file");
        if (!target.replaceWithText("lost"))
          require(target.loadFileAsString() == "kept",
                  "a refused replacement leaves the old content");
        else
          require(target.loadFileAsString() == "lost",
                  "an accepted replacement is whole");
      }
      require(target.replaceWithText("kept"), "replaced once let go");
#endif
      require(!folder.replaceWithText("a folder"),
              "a folder is no file to replace");
      require(!folder.getChildFile("missing/none.txt").replaceWithText("x"),
              "no folder, no file");
      require(folder.findChildFiles(File::findFilesAndDirectories, false)
                      .size() == 1,
              "no temporary file is left behind");
      require(folder.getChildFile("Song v1.2")
                          .withAddedExtension(".cydaw")
                          .getFileName() == "Song v1.2.cydaw" &&
                  folder.getChildFile("Song v1.CyDAW")
                          .withAddedExtension("cydaw")
                          .getFileName() == "Song v1.CyDAW" &&
                  folder.getChildFile("Song")
                          .withAddedExtension("cydaw")
                          .getFileName() == "Song.cydaw",
              "a dot in a name is not its extension");
      require(folder.deleteRecursively(), "remove atomic writes fixture");
    }
#if defined(_WIN32)
    {
      // Recycled, or left where it is: never deleted for good.
      const auto folder = File::createTempFile("-bin");
      require(folder.createDirectory().wasOk(), "recycle bin fixture");
      const auto kept = folder.getChildFile("kept.txt");
      require(kept.replaceWithText("work"), "a file to put in the bin");
      require(!folder.getChildFile("missing.txt").moveToTrash(),
              "nothing there, nothing recycled");
      // The same one through a share: Windows has no bin there. (Where the
      // disk's own share is open to this account.)
      const auto path = kept.getFullPathName();
      const File shared("\\\\127.0.0.1\\" + path.substring(0, 1) + "$" +
                        path.substring(2));
      if (shared.existsAsFile())
        require(!shared.moveToTrash() && kept.loadFileAsString() == "work",
                "a file a share would delete for good stays");
      require(kept.moveToTrash() && !kept.exists(), "a file goes to the bin");
      require(folder.deleteRecursively(), "remove the bin fixture");
    }
#endif
    auto xml =
        XmlDocument::parse("<track><clip name='a'/><clip name='b'/></track>");
    require(xml && xml->getChildWithTagNameIterator("clip").size() == 2 &&
                xml->getChildElement(1)->getStringAttribute("name") == "b",
            "project XML traversal");
    require(!XmlDocument::parse("<broken>"), "invalid XML rejected");
    auto folder=File::createTempFile("-files");require(folder.createDirectory().wasOk(),"file mask fixture");require(folder.getChildFile("one.wav").create()&&folder.getChildFile("two.FLAC").create()&&folder.getChildFile("ignore.txt").create(),"file mask inputs");require(folder.findChildFiles(File::findFiles,false,"*.wav;*.flac").size()==2,"multiple extension filter retains MIDI stems");require(folder.deleteRecursively(),"remove file mask fixture");
  require(file.deleteFile(), "remove private test project");
    // The servers a text names, and what only looks like one.
    const auto hosts = [](std::string_view text) {
      std::vector<std::string> named;
      path_trust::forEachHost(text, [&named](const std::string& host) { named.push_back(host); });
      return named;
    };
    using Names = std::vector<std::string>;
    require(hosts(R"(\\Nas\music\kick.wav)") == Names{"nas"} && hosts("//nas/music/kick.wav") == Names{"nas"}, "a share is a server");
    require(hosts(R"(\\host@8080\dav\x)") == Names{"host@8080"}, "a web share too");
    require(hosts(R"(\\?\UNC\far\share\x.wav)").back() == "far", "a device path names its server");
    require(hosts(R"({"sample":"\\\\nas\\kit\\a.wav"})") == Names{"nas"}, "a path kept as JSON in a text");
    require(hosts(R"({"sample":"\u005c\u005cn\u0061s\u005ckit\u005ca.wav"})") == Names{"nas"}, "whatever way it is written");
    require(hosts("<region> sample=\\\\nas\\kit\\a.wav") == Names{"nas"}, "a path in an SFZ text");
    require(hosts("\\\\n\xc3\xa9o\\kit\\a.wav") == Names{"n_o"}, "a name that is not ASCII, as hostOf gives it");
    require(hosts("AAAA//mugx/uplt+s0s//ab/cd").empty(), "base64 names no server");
    require(hosts("C:/kits//deep/kick.wav").empty() && hosts("https://example.org/a/b").empty(), "neither do two slashes in a path, nor an address");
    require(hosts("//----/ a script /----//").empty(), "nor a line in a script");
    std::cout << "CyDaw original text/document/DSP state passed without JUCE\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
