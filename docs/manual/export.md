# Export

Choose **File > Export Audio…** or press **Ctrl+Shift+R** to save the song as an audio file.

![The export window](images/export.png)

1. Choose the **format**.
2. Choose the **range**: **Whole song**, **Loop range**, or **Custom** with a start and an end in beats.
3. Choose the output file with **Browse…**.
4. Click **Export**. This is faster than playing the song, and a song that is playing plays on.

The file contains what you hear from the master: muted tracks are missing, and if a track is soloed, only that one is in it.
The metronome is never exported. **Whole song** also includes the end of the reverb and the echoes.

## Which settings?

| Purpose | Format |
|---|---|
| Streaming services, mastering | WAV, 24-bit, 44.1 or 48 kHz |
| CD | WAV, 16-bit, 44.1 kHz, with **Dither** |
| Further work in another program | WAV, 32-bit float |
| Sending to friends | MP3, 320 kbps |

- **Normalize** raises or lowers the whole file so that its loudest peak is just below the maximum.
- For MP3, you can enter a **title** and an **artist**, which music players show.

After the export, the window shows the length and the highest peak of the file. If the peak of a WAV or MP3 is at 0 dB or above,
the loudest moments may be distorted: lower the master volume and export again.

Single tracks (stems) can so far only be exported by an [AI agent](ai-agent.md): "Export the drums and the bass as separate
WAV files."
