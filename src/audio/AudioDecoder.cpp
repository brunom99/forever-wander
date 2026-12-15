// Décodeurs tiers (domaine public) : compilés dans cette seule unité, sans avertissements.
#define DR_MP3_IMPLEMENTATION
#include <dr_mp3.h>
#include <stb_vorbis.c>

#include "audio/AudioDecoder.hpp"

#include <cstring>
#include <utility>

namespace wow {
namespace {

class VorbisDecoder final : public AudioDecoder {
public:
    explicit VorbisDecoder(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {
        int error = 0;
        vorbis_ = stb_vorbis_open_memory(bytes_.data(), int(bytes_.size()), &error, nullptr);
        if (vorbis_) info_ = stb_vorbis_get_info(vorbis_);
    }
    ~VorbisDecoder() override {
        if (vorbis_) stb_vorbis_close(vorbis_);
    }
    bool valid() const { return vorbis_ && info_.channels > 0 && info_.sample_rate > 0; }
    int channels() const override { return info_.channels; }
    int rate() const override { return int(info_.sample_rate); }
    size_t read(float* out, size_t frames) override {
        return size_t(stb_vorbis_get_samples_float_interleaved(vorbis_, info_.channels, out,
                                                               int(frames) * info_.channels));
    }
    bool rewind() override { return stb_vorbis_seek_start(vorbis_) != 0; }

private:
    std::vector<uint8_t> bytes_;
    stb_vorbis* vorbis_ = nullptr;
    stb_vorbis_info info_{};
};

class Mp3Decoder final : public AudioDecoder {
public:
    explicit Mp3Decoder(std::vector<uint8_t> bytes) : bytes_(std::move(bytes)) {
        ok_ = drmp3_init_memory(&mp3_, bytes_.data(), bytes_.size(), nullptr) != 0;
    }
    ~Mp3Decoder() override {
        if (ok_) drmp3_uninit(&mp3_);
    }
    bool valid() const { return ok_ && mp3_.channels > 0 && mp3_.sampleRate > 0; }
    int channels() const override { return int(mp3_.channels); }
    int rate() const override { return int(mp3_.sampleRate); }
    size_t read(float* out, size_t frames) override { return size_t(drmp3_read_pcm_frames_f32(&mp3_, frames, out)); }
    bool rewind() override { return drmp3_seek_to_pcm_frame(&mp3_, 0) != 0; }

private:
    std::vector<uint8_t> bytes_;
    drmp3 mp3_{};
    bool ok_ = false;
};

} // namespace

std::unique_ptr<AudioDecoder> AudioDecoder::open(std::vector<uint8_t> bytes) {
    if (bytes.size() < 4) return nullptr;
    if (std::memcmp(bytes.data(), "OggS", 4) == 0) {
        auto decoder = std::make_unique<VorbisDecoder>(std::move(bytes));
        return decoder->valid() ? std::move(decoder) : nullptr;
    }
    auto decoder = std::make_unique<Mp3Decoder>(std::move(bytes));  // ID3 ou trame MP3 directe
    return decoder->valid() ? std::move(decoder) : nullptr;
}

} // namespace wow
