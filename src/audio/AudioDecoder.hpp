#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace wow {

// Décodeur en continu d'un fichier son du jeu (Ogg Vorbis ou MP3) gardé en mémoire.
class AudioDecoder {
public:
    // nullptr si le format n'est pas reconnu ou le fichier illisible.
    static std::unique_ptr<AudioDecoder> open(std::vector<uint8_t> bytes);
    virtual ~AudioDecoder() = default;

    virtual int channels() const = 0;
    virtual int rate() const = 0;
    // Échantillons flottants entrelacés ; retourne le nombre de trames lues (0 : fin du fichier).
    virtual size_t read(float* out, size_t frames) = 0;
    virtual bool rewind() = 0;
};

} // namespace wow
