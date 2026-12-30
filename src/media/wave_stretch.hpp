// Plays 16-bit PCM faster or slower without changing its pitch: overlapping pieces
// of the sound are read at the new speed, each moved to where it continues the
// piece before (WSOLA).  Without pitch keeping the samples are only spread.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

namespace mikudancestudio {

class WaveStretch {
public:
    // read(frames, out): appends up to `frames` frames, fewer at the end.
    using Read = std::function<int(int frames, std::int16_t* out)>;

    WaveStretch(int channels, int rate, double speed, bool keepPitch, Read read)
        : channels_(channels), speed_(speed), keepPitch_(keepPitch), hop_(rate / 50),
          reach_(rate / 100), read_(std::move(read)),
          tail_(static_cast<std::size_t>(hop_ * channels), 0) {}

    // False when the sound ended before the first of these frames.
    bool Fill(std::int16_t* out, int frames) {
        int done = 0;
        while (done < frames) {
            if (readyAt_ == ready_.size() && !Next())
                break;
            const int part =
                (std::min)(frames - done, static_cast<int>((ready_.size() - readyAt_) / channels_));
            std::copy_n(ready_.data() + readyAt_, part * channels_, out + done * channels_);
            readyAt_ += static_cast<std::size_t>(part * channels_);
            done += part;
        }
        std::fill(out + done * channels_, out + frames * channels_, std::int16_t(0));
        return done > 0 || frames == 0;
    }

private:
    bool Next() {
        ready_.resize(static_cast<std::size_t>(hop_ * channels_));
        readyAt_ = 0;
        const bool more = keepPitch_ ? NextPiece() : NextSpread();
        if (!more)
            ready_.clear();
        return more;
    }

    // Makes the frames [first, first + count) of the source available.
    const std::int16_t* Source(std::int64_t first, int count) {
        if (first > base_ + 8 * hop_) { // forget what is behind
            const std::int64_t drop = (std::min)(
                first - base_ - 4 * hop_, static_cast<std::int64_t>(source_.size() / channels_));
            source_.erase(source_.begin(), source_.begin() + drop * channels_);
            base_ += drop;
        }
        const std::int64_t need = first + count - base_;
        const std::int64_t have = static_cast<std::int64_t>(source_.size() / channels_);
        if (need > have) {
            const int missing = static_cast<int>(need - have);
            source_.resize(static_cast<std::size_t>(need * channels_), 0);
            if (!ended_) {
                const int got = read_(missing, source_.data() + have * channels_);
                if (got < missing) {
                    ended_ = true;
                    end_ = base_ + have + got;
                    std::fill(source_.begin() +
                                  static_cast<std::ptrdiff_t>((have + got) * channels_),
                              source_.end(), std::int16_t(0));
                }
            }
        }
        return source_.data() + (first - base_) * channels_;
    }

    bool NextPiece() {
        const std::int64_t ideal = static_cast<std::int64_t>(position_);
        const std::int64_t low = (std::max)(std::int64_t(0), ideal - reach_);
        const int span = static_cast<int>(ideal + reach_ - low);
        const std::int16_t* const from = Source(low, span + 2 * hop_);
        if (ended_ && ideal >= end_)
            return false;
        int best = static_cast<int>(ideal - low);
        if (started_) {
            double top = -1e30;
            for (int shift = 0; shift <= span; shift += 4) {
                const std::int16_t* const piece = from + shift * channels_;
                double sum = 0, power = 1;
                for (int i = 0; i < hop_ * channels_; i += 4 * channels_) {
                    sum += static_cast<double>(piece[i]) * tail_[static_cast<std::size_t>(i)];
                    power += static_cast<double>(piece[i]) * piece[i];
                }
                const double score = sum / std::sqrt(power);
                if (score > top) {
                    top = score;
                    best = shift;
                }
            }
        }
        const std::int16_t* const piece = from + best * channels_;
        for (int i = 0; i < hop_; ++i) {
            const float in = started_ ? static_cast<float>(i) / static_cast<float>(hop_) : 1.0f;
            for (int c = 0; c < channels_; ++c) {
                const std::size_t at = static_cast<std::size_t>(i * channels_ + c);
                ready_[at] = static_cast<std::int16_t>(tail_[at] * (1.0f - in) + piece[at] * in);
            }
        }
        std::copy_n(piece + hop_ * channels_, hop_ * channels_, tail_.begin());
        started_ = true;
        position_ += hop_ * speed_;
        return true;
    }

    bool NextSpread() {
        const std::int64_t first = static_cast<std::int64_t>(position_);
        const std::int16_t* const from = Source(first, static_cast<int>(hop_ * speed_) + 3);
        if (ended_ && first >= end_)
            return false;
        for (int i = 0; i < hop_; ++i) {
            const double at = position_ + i * speed_ - static_cast<double>(first);
            const int index = static_cast<int>(at);
            const double part = at - index;
            for (int c = 0; c < channels_; ++c)
                ready_[static_cast<std::size_t>(i * channels_ + c)] =
                    static_cast<std::int16_t>(from[index * channels_ + c] * (1 - part) +
                                              from[(index + 1) * channels_ + c] * part);
        }
        position_ += hop_ * speed_;
        return true;
    }

    int channels_;
    double speed_;
    bool keepPitch_;
    int hop_, reach_; // frames: 20 ms pieces, moved by up to 10 ms
    Read read_;
    std::vector<std::int16_t> tail_, ready_, source_;
    std::size_t readyAt_ = 0;
    double position_ = 0;   // source frame of the next piece
    std::int64_t base_ = 0; // source frame of source_[0]
    std::int64_t end_ = 0;
    bool ended_ = false, started_ = false;
};

} // namespace mikudancestudio
