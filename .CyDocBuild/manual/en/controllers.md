---
id: controllers
title: MIDI, OSC and hardware controllers
description: Learn hardware controls and configure feedback.
order: 28
kind: guide
previous: welcome
next: sync
section: Manual / Connections and assistance
revision: aa2fae59b0f622e5
---

## Overview {#overview}

Open CTRL or Options > Controllers and inputs. Devices identify hardware; rules translate its controls into CyDAW targets. This mapping is separate from simply enabling MIDI notes on an instrument track. Learning can start from hardware or from a highlighted software control.


~~~image
{"id": "figure-automation", "src": "assets/automation-en.svg", "alt": "A hardware rule changes a parameter; automation and modulation can also address it.", "title": "A hardware rule changes a parameter; automation and modulation can also address it.", "controls": "minimal"}
~~~

*A hardware rule changes a parameter; automation and modulation can also address it.*


The same window contains **Devices**, **Detected hardware**, **All assignments** and **Musical keyboard**. Enable physical MIDI ports under Detected hardware. Musical keyboard contains the note-playing switch, octave, velocity and key preview, plus **Create a keyboard controller** for custom rules. Right-click the transport keyboard icon to open that pane. Audio settings now contain only the audio device and sound-card routing, with a button to open Controllers and inputs.

## Create and learn {#learn}
Add a device, move a control to identify its input or select the input manually. MIDI, computer keyboard, supported gamepad plugin and OSC endpoints are distinct families. For OSC create a UDP endpoint and set listening/return host/ports; it is controller traffic, not audio streaming.

Enable Learn in the device rules and move each control. Select a rule, name it and choose knob/fader/encoder/button/toggle/pad/axis behaviour. The Notes option controls whether its MIDI input also plays the selected instrument. Feedback chooses an output for LEDs, motor faders, tablet state or supported gamepad response.

## Transform and assign {#rules}
Input range, inversion, curve, relative-encoder decoding, toggle, threshold, dead zone, steps and output range act in order; feedback uses the inverse path where supported. Encoders need the correct relative format. Add one or several targets, by search or Click target in CyDAW. Set target range and pickup so a hardware fader can catch the current value without jumping.

MIDI addresses include cc/channel/number, note/channel/note, pb/channel, at/channel and pc/channel/program. Keyboard uses key/Name; OSC uses its received address. Check the monitor to separate missing hardware events from a wrong target binding.

## Fine values {#fine}
Some controls say more than 128 values, in several messages: a pair of controllers (14 bits), an NRPN, an RPN, a maker's own system exclusive message. Learn recognises them: move the control and the rule takes the whole of it, never one half. Feedback is sent back the same way. Encoders that send steps are read as two's complement, around 64 or sign bit; an encoder's relative decoding can also be found as it turns.

## Motor fader surfaces {#surfaces}
A surface that speaks the **Mackie Control** protocol, or is set to it, is used through the **Mackie Control surface** profile (**Mackie Control extender** for an extension unit). Eight strips show eight tracks; several units make one row. Faders are the volumes and the master, and never fight a hand that touches them. V-Pots are the pans; PLUG-IN, EQ or INSTRUMENT gives them the settings of the selected track's devices, named on the displays. FLIP exchanges the two. REC, SOLO, MUTE, SELECT, BANK, CHANNEL, the transport, CYCLE and the wheel do what they say, with their lights; meters follow the tracks. HUI is not supported.

## Profiles and files {#profiles}
A profile is a ready-made controller: its rules and what they move. When hardware of a known name is plugged in, CyDAW proposes the profile; it is applied only when you choose **Use it**. **Profiles...** lists them all. Shipped: Mackie Control surfaces, 8 knobs + 8 faders, 16 pads playing scenes, encoders in each relative mode, and the 16n Faderbank from its published user guide. A brand's profile is shipped only when its maker publishes the messages; the file names the document.

Right-click a device to keep it as a profile of yours, or to export it as a readable JSON file with its rules and assignments. On import, assignments to tracks the project lacks are left out and counted. A port unplugged and plugged again comes back by itself, and the hardware is told its lights, faders and displays again.

A hardware synth played by a track is another matter: see [external synths](doc:synths#external).

## Direct MIDI and macros {#direct-midi}

In a rule, use **+ Direct MIDI destination**, choose CC, Note, Pitch bend or Pressure, then set channel and number. Messages enter CyDAW's live MIDI input; arm/select the instrument track and configure its live input as usual. This does not install a virtual MIDI port for other applications.

A macro is one rule with several destinations. For example, map a gamepad's left stick to pitch bend and CC 74, and also to a track parameter. Each destination has its own output range; transformations before the destinations are shared. Keyboard, MIDI, OSC and application-plugin sources use the same rules. Add **Drawn curve** to the transformation chain, drag its 17 knots, or double-click the graph to restore a straight line. The response is interpolated between knots. A non-monotonic curve has several possible inverses; feedback uses its first nearest segment.

On Windows, the desktop application captures computer keyboard and mouse through a dedicated Raw Input service while CyDAW has focus. Musical key presses and mapped MIDI destinations do not wait for an interface frame. Text fields and Ctrl/Alt/Windows shortcuts suppress computer-keyboard controls. Focus loss, device removal, remapping and shutdown release held notes. Computer keyboards and mice are currently grouped into one source per family. Other platforms retain the keyboard UI fallback; exported plugin instances do not register this desktop capture.

Mouse addresses are `button/left`, `button/right`, `button/middle`, `button/x1`, `button/x2`, normalized screen position `axis/x`, `axis/y`, and relative `wheel`. Use **Relative** with two's-complement encoding for the wheel. The XInput application plugin supplies each connected Xbox-compatible controller, including sticks, triggers and buttons. Other hardware can provide raw addresses through the public `.cyctl` controller-plugin ABI; arbitrary HID protocols are not decoded automatically.

MIDI conversion runs on the input/provider thread. Commands that modify the DAW are dispatched safely on the application thread and can wait if that thread is busy. The audio callback does not execute controller configuration or UI commands. Controller definitions, curves and global MIDI assignments are saved with the application settings; existing project-specific DAW assignments remain in the project.

## Scope and persistence {#scope}
Ctrl+M or the CTRL context menu activates interface learning: click a highlighted control, then move hardware. Escape cancels learning. Track/device targets belong to the project; transport, DJ, master and selected-track targets may be global. Changing the device's input/return carries its rules. Duplicate a device for similar hardware, then identify the new input before using it.


See [MIDI setup](doc:setup#midi), [modulators](doc:modulators) and [transport sync](doc:sync).
