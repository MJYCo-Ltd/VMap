#pragma once

#include <QByteArray>
#include <functional>
#include <memory>

// Internal process-shared tile source. Start after the first presented frame.
// Callbacks run on the worker, once, with empty bytes on failure or shutdown.
// Imagery is compressed JPEG/PNG; terrain is 150 x 150 signed little-endian int16.
class TiandituTiles
{
public:
    // Highest imagery level confirmed to contain real DataServer imagery.
    // Consumers select their own LOD below this shared service capability.
    static constexpr int MaximumImageLevel = 18;
    // Critical is the visible image/eye-height centre, including its ancestors.
    enum class Priority { Background, Foreground, Critical };
    static std::shared_ptr<TiandituTiles> Acquire();
    ~TiandituTiles();
    void Start();
    void Request(bool terrain, int level, int x, int y,
                 std::function<void(QByteArray)> ready);
    // Cancellation removes only this consumer; other consumers of the same tile
    // keep their shared download. The predicate runs on the tile worker.
    void Request(bool terrain, int level, int x, int y,
                 std::function<void(QByteArray)> ready, std::function<bool()> cancelled);
    // Priority belongs to this consumer, so a shared tile returns to background
    // FIFO scheduling once its last foreground consumer has cancelled.
    // Merging a new centre consumer promotes an already queued tile; retiring
    // it restores the highest remaining consumer's priority.
    void Request(bool terrain, int level, int x, int y,
                 std::function<void(QByteArray)> ready, std::function<bool()> cancelled, Priority priority);

private:
    TiandituTiles();
    struct State;
    std::shared_ptr<State> state;
};
