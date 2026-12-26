# Working with an AI agent

You can connect the AI that you already use, for example Claude, and it works in the open project like a second person at
the desk. It can add tracks, write notes, choose sounds, mix, and *listen* to the result. Everything it makes is ordinary
tracks, notes and devices, which you can change or undo.

Vibe DAW needs no AI. Everything except [these functions](#what-only-the-agent-can-do-today) works without it.

## Connect

You need [Node.js](https://nodejs.org) 22.12 or newer and one of these programs: Claude Desktop, Claude Code, OpenAI Codex
(works with a ChatGPT plan), or another one that supports local MCP servers, such as Cursor. The ChatGPT chat itself cannot do this yet.

![The Connect AI window](images/connect-ai.png)

1. Click **Connect AI** at the top right.
2. Find your program and copy the text with **Copy**. It already contains the right paths for your computer.
3. Follow the sentence above the text. For Claude Code and Codex you run a command in a terminal. For Claude Desktop you add
   the text to its settings file and restart Claude.
4. Keep Vibe DAW open, and ask the agent: "Which tracks are in my Vibe DAW project?"

If you want to try it without changing your settings, use **Try it once in Claude Code**.

**Read-only:** with this box ticked, the agent can look at the project and listen to it, but it cannot change anything. That is
a good choice if you only want advice.

## What to ask for

Say what you want to hear and where. Bar numbers and track names help.

- "Write a four-bar chord progression in A minor and put it on a new track with a soft pad."
- "Add a bass line that follows the chords. Keep it simple."
- "Listen to the mix. What would you change first? Don't change anything yet."
- "The vocal gets lost in the chorus, from bar 17. Fix that without making it louder."
- "Try three presets for the lead and tell me how they differ."
- "Save a version called 'before', make the drums harder, and save it as 'after'."

## Stay in control

- You see every change at once, while the agent works.
- You can keep playing and editing while the agent listens to the song or exports it. It hears the song as it was when it
  started.
- **Ctrl+Z** undoes its steps one by one. The **Edit** menu says what the next step is.
- For larger jobs, save a [version](versions.md) first. Afterwards, **Show differences** tells you what has changed, and A/B
  lets you hear it.
- The agent cannot hear like a person. It gets measurements such as loudness, frequency balance and a picture of the
  spectrum. Its advice is a second opinion; you decide.

What the agent reads about your project goes to the provider of your AI program, as in any other chat with it.

## What only the agent can do today

These functions exist, but have no buttons yet:

| Function | Example request |
|---|---|
| [Loop a clip](clips.md#looped-clips) | "Loop the drum clip up to bar 17." |
| [Warp audio](clips.md#audio-and-the-tempo-warp) | "Make this 120 BPM loop follow the tempo." |
| [Change the pitch of an audio clip](clips.md#change-the-pitch-of-an-audio-clip) | "Tune the sample down by two semitones." |
| Find the tempo of a recording | "What tempo is this drum loop?" |
| [Group tracks](tracks.md#groups-colours-and-copies-of-tracks), and take groups apart | "Group all drum tracks." |
| Duplicate a track, change its colour | "Duplicate the lead and make the copy blue." |
| Rename, recolour or mute a clip | "Name the clips after the parts of the song." |
| [Sidechain](effects.md#compressor) | "Duck the pad with the kick." |
| Load samples into the [Sampler](instruments.md#sampler) | "Build a kit from this folder." |
| Search your sample folders | "Find a short clap in my samples." |
| Analyse the sound | "How loud is the song, and is the bass too strong?" |
| Find tracks that hide each other | "Which tracks fight with the bass, and where?" |
| Export single tracks | "Export every track as its own WAV file." |
| Automate the master | "Fade out over the last four bars." |

## If the connection does not work

See [Troubleshooting](troubleshooting.md#the-ai-agent-does-not-find-vibe-daw).
