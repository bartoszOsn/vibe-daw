# Devices and plugins

Instruments and effects are called **devices**. The sound runs through the devices of a track from left to right.

## The browser

![The browser](images/browser.png)

The browser on the left lists built-in **Instruments** and **Audio Effects**, and your **Plugins** (VST3). Type in the
search field to filter the list.

To add a device:

- double-click it, or press **Enter**: it goes to the selected track, or
- drag it onto a track or to a certain place in the device chain.

A MIDI track has one instrument, always in first place. A new instrument replaces the old one. Effects can go on every type
of track, and on the master.

## The device chain

Click a track header to see its devices. In the mixer, the **FX** button does the same, also for the master.

![Two effects on a vocal track](images/device-chain.png)

In the title bar of a device:

- the round switch at the left turns the device off (**bypass**) and on again, which is the best way to hear what it does,
- the arrow folds it to a narrow strip,
- **×** removes it, as does **Delete**.

Drag the title bar to change the order, or press **Alt+←** and **Alt+→**. The order matters: a compressor behind an EQ reacts
to the sound that the EQ has changed.

If a device has presets, the **Load preset…** list is at its top. A preset replaces all settings of the device.

## Setting values

All sliders, knobs and points in a graph work alike:

| To do this | Do that |
|---|---|
| Change | Drag. Hold **Shift** for fine steps |
| Type a value | Click the number, type, press **Enter** |
| Back to the default | Double-click the control |
| Change with the keyboard | Arrow keys. **Shift** for fine steps |

Next to every frequency there is a small piano button. It opens a keyboard, where a click on a note sets the
frequency of that note: A4 is 440 Hz.

![Choosing a frequency by its note](images/frequency-picker.png)

## VST3 plugins

1. Install the plugin as its maker describes. Vibe DAW looks in the standard VST3 folder, on Windows
   `C:\Program Files\Common Files\VST3`.
2. Click **Rescan plugins** at the bottom of the browser.
3. Add the plugin like any other device.

Click **Edit** in the device to open the plugin's own window. Its parameters are also listed in the device, so you can
[automate](automation.md) them.

A plugin that crashes during the scan cannot harm the app; the browser then says how many plugins failed. While you
use it, however, a plugin runs inside Vibe DAW, so save before you try out an unknown one.

VST2, AU and CLAP plugins are not supported.
