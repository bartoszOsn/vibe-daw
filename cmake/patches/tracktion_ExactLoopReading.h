// Vibe DAW patch (T-119), see cmake/Dependencies.cmake. Pasted INTO the class AudioFileCacheReader of Tracktion's
// playback/graph/tracktion_WaveNode.cpp (hence no include guard or namespace); it is not
// #included anywhere.
//
// Loops a section of the file whose length need not be a whole number of samples. `position` counts samples from the
// start of the first repeat and is never wrapped; repeat n occupies [start of n, start of n + 1), where the start of
// n is n * length rounded to the nearest sample. Audio thread safe: no allocation, no locks beyond the reader's own.

struct ExactLoop
{
    void set (TimeRange range, double sampleRate, AudioFileCache::Reader& cacheReader)
    {
        fileStart = toSamples (range.getStart(), sampleRate);
        length = range.getLength().inSeconds() * sampleRate;

        if (length < 1.0)
            length = 0.0; // no loop

        // The cache reader gets the longest repeat: it then keeps the loop start loaded ahead of each wrap. Reads
        // never go past the current repeat, so its own wrapping is not used.
        const auto longestRepeat = static_cast<SampleCount> (std::ceil (length));
        cacheReader.setLoopRange ({ fileStart, fileStart + longestRepeat });
    }

    bool isActive() const { return length > 0.0; }

    SampleCount startOfRepeat (SampleCount n) const
    {
        return static_cast<SampleCount> (std::floor (static_cast<double> (n) * length + 0.5));
    }

    SampleCount repeatAt (SampleCount pos) const
    {
        auto n = static_cast<SampleCount> (std::floor (static_cast<double> (pos) / length));

        if (pos >= startOfRepeat (n + 1))
            ++n;
        else if (pos < startOfRepeat (n))
            --n;

        return n;
    }

    SampleCount fileStart = 0, position = 0;
    double length = 0.0; // in samples of the file; 0 = no loop
};

ExactLoop exactLoop;

bool readExactLoop (choc::buffer::ChannelArrayView<float>& destBuffer)
{
    using choc::buffer::FrameCount;
    const auto numFrames = destBuffer.getNumFrames();
    bool allOk = true;

    for (FrameCount done = 0; done < numFrames;)
    {
        const auto repeat = exactLoop.repeatAt (exactLoop.position);
        const auto start = exactLoop.startOfRepeat (repeat);
        const auto left = exactLoop.startOfRepeat (repeat + 1) - exactLoop.position;
        const auto numToRead = static_cast<FrameCount> (std::min (static_cast<SampleCount> (numFrames - done), left));

        auto section = destBuffer.getFrameRange ({ done, done + numToRead });
        auto buffer = toAudioBuffer (section);
        reader->setReadPosition (exactLoop.position - start); // relative to the loop start
        allOk = reader->readSamples (static_cast<int> (numToRead), buffer, destChannelSet, 0, sourceChannelSet, timeoutMs)
                && allOk;

        exactLoop.position += numToRead;
        done += numToRead;
    }

    return allOk;
}
