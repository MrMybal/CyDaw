#pragma once
#include <cydaw/audio/Devices.h>
#include <cydaw/base/Xml.h>
#include <cydaw/midi/Devices.h>
namespace cydaw::integration {
class DeviceManager final {
  struct Impl;
  std::unique_ptr<Impl> impl_;

public:
  struct AudioDeviceSetup {
    base::Text inputDeviceName, outputDeviceName;
    double sampleRate{};
    int bufferSize{};
    audio::ChannelSet inputChannels, outputChannels;
    bool useDefaultInputChannels = true, useDefaultOutputChannels = true;
  };
  DeviceManager();
  ~DeviceManager();
  DeviceManager(const DeviceManager &) = delete;
  // Injected factories support a real Core null backend and deterministic
  // tests.
  explicit DeviceManager(std::vector<std::unique_ptr<audio::DeviceType>> types);
  base::Text initialise(int inputs, int outputs, const base::XmlElement *,
                        bool fallback);
  audio::Device *getCurrentAudioDevice() const;
  AudioDeviceSetup getAudioDeviceSetup() const;
  void getAudioDeviceSetup(AudioDeviceSetup &out) const {
    out = getAudioDeviceSetup();
  }
  base::Text setAudioDeviceSetup(const AudioDeviceSetup &, bool);
  const base::Array<audio::DeviceType *> &getAvailableDeviceTypes() const;
  audio::DeviceType *getCurrentDeviceTypeObject() const;
  base::Text getCurrentAudioDeviceType() const;
  void setCurrentAudioDeviceType(const base::Text &, bool);
  base::CriticalSection &getAudioCallbackLock();
  void addAudioCallback(audio::DeviceCallback *);
  void removeAudioCallback(audio::DeviceCallback *);
  void closeAudioDevice();
  void restartLastAudioDevice();
  // Its owner's thread, often: a sound card that stopped by itself (pulled
  // out, taken by another program) is closed, then taken back as soon as it
  // is there again; without its input when only the output is.
  enum class Watch { steady, lost, restored, restoredWithoutInput };
  Watch watch();
  // The card waited for: empty while there is none.
  base::Text lostDevice() const;
  // Blocks that took longer to make than they last: heard as crackles.
  std::uint32_t overloads() const;
  std::unique_ptr<base::XmlElement> createStateXml() const;
  double getCpuUsage() const;
  void setMidiInputDeviceEnabled(const base::Text &, bool);
  bool isMidiInputDeviceEnabled(const base::Text &) const;
  // The inputs plugged in now, from time to time (control thread): those
  // enabled that went are closed, and opened again once they are back.
  void refreshMidiInputs(const base::Array<midi::DeviceInfo> &);
  void addMidiInputDeviceCallback(const base::Text &, midi::InputCallback *);
  void removeMidiInputDeviceCallback(const base::Text &, midi::InputCallback *);
};
} // namespace cydaw::integration
