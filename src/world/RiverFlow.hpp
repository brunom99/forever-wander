#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>
#include <vector>

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include "formats/Liquid.hpp"

namespace wow {

class CascStorage;
struct Wdt;

// Courant des rivières, déduit des paliers des liquides : la surface de l'eau du jeu est plate
// dans une rivière, mais chaque nappe se déverse dans une eau plus basse (chute, mer). Pour chaque
// nappe plate (eau, lave, slime ; pas l'océan) : sorties = bords qui touchent une eau plus basse ou
// la mer, entrées = bords qui touchent une eau plus haute ; distances à travers l'eau seulement,
// courant = pente de (distance à l'entrée - distance à la sortie), lissée. Suit les méandres ; une
// nappe sans entrée ni sortie (lac, mare) reste immobile.
class FlowField {
public:
    // Courant d'un carré (gx, gz : carrés de kUnitSize depuis l'origine), en fraction de la vitesse
    // des rivières (longueur <= 1), axes x et z du viewer.
    glm::vec2 cell(int gx, int gz, bool* exists = nullptr) const;
    // Courant au sommet de liquide (coin de carrés) : moyenne des carrés d'eau voisins.
    glm::vec2 atVertex(const glm::vec3& position) const;
    // Range le courant dans les bits 8 à 23 de WaterVertex::kind (deux int8, x puis z), et raccorde
    // les paliers : un sommet entre carrés d'altitudes proches mais différentes (marche de rivière) prend
    // l'altitude de la plus haute (la nappe basse monte jusqu'à elle) : une pente continue au lieu de plans séparés.
    // Comparé coin par coin (altitudes réelles des sommets) : une nappe en pente n'est pas modifiée.
    void apply(std::vector<WaterVertex>& vertices) const;
    // Altitude d'un carré de liquide courant (NaN : aucun).
    float cellLevel(int gx, int gz) const;
    // Altitude raccordée d'un sommet de liquide courant (sinon : altitude inchangée).
    float blendedHeight(const glm::vec3& position) const;

    struct Stats {
        int tiles = 0, cells = 0, regions = 0, flowingRegions = 0, flowingCells = 0;
        double seconds = 0.0;
    } stats;

private:
    friend std::shared_ptr<FlowField> computeRiverFlow(const CascStorage&, const Wdt&, const std::atomic<bool>&);
    struct Tile {
        std::vector<int8_t> flow;   // 128 x 128 x 2
        std::vector<uint8_t> water; // 128 x 128 : carré de liquide courant
        std::vector<float> level;   // 128 x 128 : altitude du carré
        std::vector<int8_t> corner; // 128 x 128 x 4 : altitude des coins, écart à level en cm
    };
    std::array<std::unique_ptr<Tile>, 64 * 64> tiles_;
};

// Calcul complet sur une carte (quelques secondes) ; nullptr si annulé.
std::shared_ptr<FlowField> computeRiverFlow(const CascStorage& storage, const Wdt& wdt, const std::atomic<bool>& cancel);

// Calcul en arrière-plan, au chargement d'une carte.
class RiverFlow {
public:
    RiverFlow(const CascStorage& storage, const Wdt& wdt);
    ~RiverFlow();
    RiverFlow(const RiverFlow&) = delete;
    RiverFlow& operator=(const RiverFlow&) = delete;

    // Résultat, une fois prêt (sinon nullptr).
    std::shared_ptr<const FlowField> field() const { return done_.load() ? field_ : nullptr; }

private:
    std::shared_ptr<FlowField> field_;
    std::atomic<bool> cancel_{false}, done_{false};
    std::thread thread_;
};

} // namespace wow
