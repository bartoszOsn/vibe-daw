// TEMPORARY (T-215 measurement), removed before the task ends.
#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/TimingTrace.h"

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <iostream>

namespace
{
using Clock = std::chrono::steady_clock;
double ms (Clock::time_point start)
{
    return std::chrono::duration<double, std::milli> (Clock::now() - start).count();
}
struct Sample
{
    double wall, cpu;
};
void report (const std::string& name, std::vector<Sample> samples)
{
    std::sort (samples.begin(), samples.end(), [] (const Sample& a, const Sample& b) { return a.wall < b.wall; });
    std::cout << "T-215 probe " << name << ": n " << samples.size() << " median " << samples[samples.size() / 2].wall
              << " p99 " << samples[samples.size() * 99 / 100].wall << " longest (cpu):";
    for (std::size_t i = samples.size() - 5; i < samples.size(); ++i)
        std::cout << " " << samples[i].wall << " (" << samples[i].cpu << ")";
    std::cout << " ms" << std::endl;
}
} // namespace

TEST_CASE ("T-215 TEMP append probe", "[.probe]")
{
    const vibe::test::TempDir dir;
    juce::MemoryBlock content (8000, true);
    for (const bool high : {false, true})
        for (const std::string mode : {"append", "overwrite", "mapped"})
        {
            const auto file = dir.file ("journal-" + juce::String (mode) + (high ? "h" : "n"));
            constexpr int capacity = 4 << 20;
            if (mode != "append")
                REQUIRE (file.replaceWithData (juce::MemoryBlock (capacity, true).getData(), capacity));
            juce::FileOutputStream output (file, 1);
            output.setPosition (0);
            std::unique_ptr<juce::MemoryMappedFile> map;
            if (mode == "mapped")
                map = std::make_unique<juce::MemoryMappedFile> (file, juce::MemoryMappedFile::readWrite);
            std::atomic<bool> stop{false};
            std::thread writer (
                [&]
                {
                    while (!stop)
                    {
                        const juce::TemporaryFile temporary (dir.file ("settings"));
                        {
                            juce::FileOutputStream stream (temporary.getFile());
                            stream.write (content.getData(), content.getSize());
                            stream.flush();
                        }
                        temporary.overwriteTargetFileWithTemporary();
                    }
                });
            vibe::trace::setHighPriority (high);
            std::vector<Sample> samples;
            juce::int64 end = 0;
            for (const auto start = Clock::now(); ms (start) < 2500.0;)
            {
                const auto used = vibe::trace::usage();
                const auto before = Clock::now();
                if (map != nullptr)
                    std::memcpy (static_cast<char*> (map->getData()) + end, content.getData(), content.getSize());
                else
                {
                    output.setPosition (end);
                    output.write (content.getData(), content.getSize());
                }
                samples.push_back ({ms (before), vibe::trace::usage().cpuMs - used.cpuMs});
                end += static_cast<juce::int64> (content.getSize());
                if (end + 8000 > capacity)
                    end = 0;
                juce::Thread::sleep (2);
            }
            vibe::trace::setHighPriority (false);
            stop = true;
            writer.join();
            report (mode + (high ? " high" : " normal"), std::move (samples));
        }
}

TEST_CASE ("T-215 TEMP delete probe", "[.probe]")
{
    const vibe::test::TempDir dir;
    const auto wav = dir.file ("loop.wav");
    REQUIRE (vibe::test::writeSineWav (wav, 10.0, 220.0, 48000.0, 2));
    for (const bool high : {false, true})
    {
        std::vector<Sample> samples;
        for (int i = 0; i < 40; ++i)
        {
            const auto folder = dir.file ("staging").getChildFile ("audio");
            REQUIRE (folder.createDirectory().wasOk());
            for (int n = 0; n < 4; ++n)
                REQUIRE (wav.copyFileTo (folder.getChildFile ("loop " + juce::String (n) + ".wav")));
            juce::Thread::sleep (20);
            vibe::trace::setHighPriority (high);
            const auto used = vibe::trace::usage();
            const auto before = Clock::now();
            CHECK (dir.file ("staging").deleteRecursively());
            samples.push_back ({ms (before), vibe::trace::usage().cpuMs - used.cpuMs});
            vibe::trace::setHighPriority (false);
        }
        report (std::string ("delete") + (high ? " high" : " normal"), std::move (samples));
    }
}
