/*
 * Copyright (c) 2025, Jefferson Science Associates, all rights reserved.
 * See LICENSE.txt file.
 * Thomas Jefferson National Accelerator Facility
 * Experimental Physics Software and Computing Infrastructure Group
 * 12000, Jefferson Ave, Newport News, VA 23606
 * Phone : (757)-269-7100
 *
 * ERSAP actor that processes GluEx physics event data delivered over the
 * AFECS transient (xMsg) transport by EjfatReceiverActor.
 *
 * @author gurjyan
 * @project ersap-actor
 */

#ifndef HAIDIS_GLUEX_ACTOR_HPP
#define HAIDIS_GLUEX_ACTOR_HPP

#include <ersap/engine.hpp>
#include <ersap/engine_data.hpp>
#include <ersap/engine_data_type.hpp>
#include <atomic>
#include <string>
#include <memory>
#include <set>
#include <vector>
#include <cmath>

namespace ersap {
namespace coda {

/**
 * Simple Lorentz four-vector for physics calculations.
 * Stores (E, Px, Py, Pz) with particle mass.
 */
struct LorentzVector {
    double E, Px, Py, Pz;
    double mass;

    LorentzVector(double e = 0.0, double px = 0.0, double py = 0.0, double pz = 0.0, double m = 0.0)
        : E(e), Px(px), Py(py), Pz(pz), mass(m) {}

    // Vector addition
    LorentzVector operator+(const LorentzVector& other) const {
        return LorentzVector(E + other.E, Px + other.Px, Py + other.Py, Pz + other.Pz, 0.0);
    }

    // Invariant mass squared: M^2 = E^2 - P^2
    double M2() const {
        return E*E - (Px*Px + Py*Py + Pz*Pz);
    }

    // Invariant mass: M = sqrt(max(M^2, 0))
    double M() const {
        double m2 = M2();
        return m2 >= 0.0 ? std::sqrt(m2) : 0.0;
    }
};

/**
 * GluEx event data structure.
 * Contains four-vectors for reconstructed particles plus kinematic fit results.
 */
struct EventData {
    LorentzVector pip;     // π+ four-vector
    LorentzVector pim;     // π- four-vector
    LorentzVector g1;      // γ1 four-vector
    LorentzVector g2;      // γ2 four-vector
    double imass_kfit;     // Invariant mass from kinematic fit
    double imassGG_kfit;   // γγ invariant mass from kinematic fit
    double kfit_prob;      // Kinematic fit probability/confidence
    double data_id;        // data ID
};

/**
 * Results from GluEx Dalitz analysis.
 * X and Y are Dalitz plot coordinates for eta -> π+π-π0 decay.
 */
struct GluexAnalysisResult {
    double X;                   // Dalitz X coordinate
    double Y;                   // Dalitz Y coordinate
    bool pass_event_selection;  // Whether event passes quality cuts
};

/**
 * ERSAP engine that consumes reassembled EJFAT events (as published by
 * EjfatReceiverActor) and performs GluEx eta-meson Dalitz analysis.
 *
 * Architecture:
 * 1. EjfatReceiverActor forwards a BYTES payload per event over AFECS/xMsg.
 * 2. Input payload layout (little-endian, native host order):
 *      [data_id (8 bytes, double)] [N × 20 doubles physics events]
 *    Each physics event: 16 four-vector components + 3 kfit scalars + 1 reserved field.
 * 3. Performs eta meson Dalitz analysis with event selection.
 * 4. Emits an ARRAY_DOUBLE: [data_id][X0][Y0]...[Xk][Yk] for passing events,
 *    or an empty array when nothing passes.
 */
class HaidisGluexActor : public ersap::Engine {
public:
    HaidisGluexActor() = default;
    virtual ~HaidisGluexActor() = default;

    // Engine interface implementation
    ersap::EngineData configure(ersap::EngineData& input) override;
    ersap::EngineData execute(ersap::EngineData& input) override;
    ersap::EngineData execute_group(const std::vector<ersap::EngineData>&) override;

    // Data type declarations
    std::vector<ersap::EngineDataType> input_data_types() const override;
    std::vector<ersap::EngineDataType> output_data_types() const override;
    std::set<std::string> states() const override;

    // Engine metadata
    std::string name() const override;
    std::string author() const override;
    std::string description() const override;
    std::string version() const override;

private:
    // GluEx physics constants (GeV)
    static constexpr double M_ETA  = 0.547862;  // η meson mass
    static constexpr double M_PIPM = 0.139570;  // π± mass
    static constexpr double M_PI0  = 0.134977;  // π0 mass

    // Configuration parameters
    bool verbose_ = false;
    double dalitzVarMin_ = -1.0;
    double dalitzVarMax_ =  1.0;

    // Statistics. Atomic because ERSAP calls execute() concurrently on
    // pool_size worker threads sharing this engine instance.
    std::atomic<std::size_t> executeCallCount_{0};  // Track how many times execute() is called
    std::atomic<std::size_t> eventCount_{0};
    std::atomic<std::size_t> errorCount_{0};
    std::atomic<std::size_t> passedEventCount_{0};

    // Minimum input payload: 1 data_id double (prepended) + at least one 20-double physics event
    static constexpr std::size_t EXPECTED_SIZE = sizeof(double) + 20 * sizeof(double);

    // Helper methods for data processing and output
    void printEventData(const EventData& ev) const;
    void printEventSummary() const;
    void printSeparator(const std::string& title = "") const;

    // GluEx physics analysis method (extracted from factored_gluex_analysis.C)
    GluexAnalysisResult analysis(const EventData& ev) const;
};

} // namespace coda
} // namespace ersap

// C interface for engine creation (required by ERSAP framework)
extern "C" std::unique_ptr<ersap::Engine> create_engine();

#endif // HAIDIS_GLUEX_ACTOR_HPP
