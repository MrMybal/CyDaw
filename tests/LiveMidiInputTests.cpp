#include <cydaw/midi/LiveChannels.h>
#include <cydaw/midi/LiveInput.h>
#include <iostream>
#include <stdexcept>
using namespace cydaw::midi;
void require(bool value, const char *text) {
  if (!value)
    throw std::runtime_error(text);
}
int main() {
  try {
    auto note = Message::noteOn(2, 60, .5f);
    require(note.isNoteOn() && note.getChannel() == 2 &&
                note.getNoteNumber() == 60 && note.getVelocity() == 64,
            "Core wire message builders");
    require(Message::noteOn(1, 60, 0).isNoteOff(),
            "zero velocity note-on releases a note");
    const std::uint8_t data[] = {1, 2, 3, 4, 5};
    auto sysex = Message::createSysExMessage(data, 5);
    auto copy = sysex;
    require(copy.isSysEx() && copy.getSysExDataSize() == 5 &&
                copy.getSysExData()[4] == 5,
            "long messages own their bytes");
    require(Message::getMidiNoteName(60, true, true, 3) == "C3",
            "note naming retains middle-C convention");
    MessageCollector collector;
    collector.reset(48000);
    EventBuffer events;
    auto message = Message::noteOn(1, 69, 100);
    message.setTimeStamp(10.001);
    collector.addMessageToQueue(message);
    auto future = Message::noteOff(1, 69);
    future.setTimeStamp(11.);
    collector.addMessageToQueue(future);
    {
      const cyaudio::AudioClockAnchor anchor{10000000000ull, 1000, 48000};
      AudioClockScope clock(anchor);
      collector.removeNextBlockOfMessages(events, 128);
    }
    require(events.getNumEvents() == 1 &&
                (*events.begin()).samplePosition == 48,
            "Core collector maps device timestamps to exact sample offsets");
    {
      const cyaudio::AudioClockAnchor anchor{11000000000ull, 48000, 48000};
      AudioClockScope clock(anchor);
      collector.removeNextBlockOfMessages(events, 128);
    }
    require(events.getNumEvents() == 1 &&
                (*events.begin()).getMessage().isNoteOff() &&
                (*events.begin()).samplePosition == 0,
            "Core collector retains future events");
    KeyboardState keyboard;
    keyboard.noteOn(3, 64, .8f);
    require(keyboard.isNoteOn(3, 64) &&
                keyboard.isNoteOnForChannels(1 << 2, 64) &&
                !keyboard.isNoteOn(2, 64),
            "native keyboard tracks channel and key");
    events.clear();
    {
      const cyaudio::AudioClockAnchor anchor{monotonicNanoseconds() + 1000000,
                                             0, 48000};
      AudioClockScope clock(anchor);
      keyboard.processNextMidiBuffer(events, 0, 512, true);
    }
    require(events.getNumEvents() == 1 &&
                (*events.begin()).getMessage().isNoteOn(),
            "native keyboard injects queued events through Core collector");
    keyboard.allNotesOff(0);
    require(!keyboard.isNoteOn(3, 64), "keyboard panic releases held keys");
    {
      // A keyboard set to channel 5 plays as on the first; an MPE controller
      // keeps its notes' channels from the second one on.
      LiveChannels channels;
      EventBuffer from, into;
      from.ensureSize(512);
      into.ensureSize(512);
      const auto heardOn = [&](const Message &message) {
        from.clear();
        into.clear();
        from.addEvent(message, 3);
        channels.add(from, into);
        require(into.getNumEvents() == 1 && (*into.begin()).samplePosition == 3,
                "a live message goes through once, at its place");
        return (*into.begin()).getMessage().getChannel();
      };
      // The same, when more comes with it: the first one's channel, and how
      // many there are.
      const auto comesAs = [&](const Message &message) {
        from.clear();
        into.clear();
        from.addEvent(message, 3);
        channels.add(from, into);
        std::vector<Message> heard;
        for (const auto event : into)
          heard.push_back(event.getMessage());
        return heard;
      };
      require(heardOn(Message::pitchWheel(5, 9000)) == 1 &&
                  heardOn(Message::noteOn(5, 60, .5f)) == 1 &&
                  heardOn(Message::controllerEvent(5, 1, 64)) == 1 &&
                  heardOn(Message::noteOff(5, 60)) == 1 &&
                  heardOn(Message::noteOn(5, 62, .5f)) == 1 &&
                  heardOn(Message::allNotesOff(9)) == 1 &&
                  !channels.several(),
              "a keyboard set to one channel is heard on the first");
      require(heardOn(Message::controllerEvent(5, 64, 127)) == 1,
              "a pedal goes down with the notes");
      // The first channel was left bent: it would stay so under every note.
      const auto turn = comesAs(Message::pitchWheel(6, 9000));
      require(turn.size() == 2 && turn[0].isPitchWheel() &&
                  turn[0].getChannel() == 1 &&
                  turn[0].getPitchWheelValue() == 8192 &&
                  turn[1].getChannel() == 6 &&
                  turn[1].getPitchWheelValue() == 9000,
              "the first channel comes back to rest when the notes leave it");
      require(heardOn(Message::noteOn(6, 64, .5f)) == 6 &&
                  heardOn(Message::pitchWheel(5, 9000)) == 5 &&
                  heardOn(Message::noteOff(5, 62)) == 1 &&
                  heardOn(Message::controllerEvent(5, 64, 0)) == 1 &&
                  heardOn(Message::controllerEvent(5, 64, 127)) == 5 &&
                  heardOn(Message::controllerEvent(5, 64, 0)) == 5 &&
                  heardOn(Message::noteOn(5, 65, .5f)) == 5 &&
                  heardOn(Message::noteOff(5, 65)) == 5 &&
                  heardOn(Message::noteOff(6, 64)) == 6 &&
                  heardOn(Message::noteOn(1, 66, .5f)) == 1,
              "a controller with a channel a note keeps them");
      channels.reset();
      require(heardOn(Message::noteOn(7, 70, .5f)) == 1,
              "another keyboard starts afresh");
      channels.reset();
      require(heardOn(Message::noteOff(7, 70)) == 1 &&
                  heardOn(Message::noteOn(7, 71, .5f)) == 1,
              "a note held meanwhile is let go of where it began");
    }
    require(collector.rejectedMessages() == 0 && events.rejectedEvents() == 0,
            "native live MIDI retains prepared messages");
    std::cout << "Native MIDI messages, timestamps, future events and keyboard "
                 "state passed without JUCE\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
