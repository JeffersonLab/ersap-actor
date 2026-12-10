/*
 * Copyright (c) 2025, Jefferson Science Associates, all rights reserved.
 * See LICENSE.txt file.
 * Thomas Jefferson National Accelerator Facility
 * Experimental Physics Software and Computing Infrastructure Group
 * 12000, Jefferson Ave, Newport News, VA 23606
 * Phone : (757)-269-7100
 *
 * Implementation of HAIDIS GluEx actor consuming events from the AFECS
 * transient transport (BYTES published by EjfatReceiverActor).
 *
 * @author gurjyan
 * @project ersap-actor
 */

#include "HaidisGluexActor.hpp"
#include <ersap/stdlib/json_utils.hpp>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <iomanip>
#include <sstream>
#include <cmath>

// C interface for engine creation
extern "C"
std::unique_ptr<ersap::Engine> create_engine()
{
    return std::make_unique<ersap::coda::HaidisGluexActor>();
}

namespace ersap {
namespace coda {

ersap::EngineData HaidisGluexActor::configure(ersap::EngineData& input) {
    auto output = ersap::EngineData{};

    if (input.mime_type() == ersap::type::JSON.mime_type()) {
        try {
            auto config = ersap::stdlib::parse_json(input);

            if (!config["dalitz_var_min"].is_null()) {
                dalitzVarMin_ = config["dalitz_var_min"].number_value();
            }
            if (!config["dalitz_var_max"].is_null()) {
                dalitzVarMax_ = config["dalitz_var_max"].number_value();
            }
            if (!config["verbose"].is_null()) {
                verbose_ = config["verbose"].bool_value();
            }

            if (verbose_) {
                std::cout << "HaidisGluexActor configuration:" << std::endl;
                std::cout << "  - Dalitz var min: " << dalitzVarMin_ << std::endl;
                std::cout << "  - Dalitz var max: " << dalitzVarMax_ << std::endl;
                std::cout << "  - Verbose: " << verbose_ << std::endl;
            }

        } catch (const std::exception& e) {
            output.set_status(ersap::EngineStatus::ERROR);
            output.set_description("Error parsing configuration: " + std::string(e.what()));
            std::cerr << "Error parsing HaidisGluexActor configuration: " << e.what() << std::endl;
            return output;
        }
    }

    if (!(dalitzVarMin_ < dalitzVarMax_)) {
        std::ostringstream msg;
        msg << "dalitz_var_min (" << dalitzVarMin_
            << ") must be strictly less than dalitz_var_max (" << dalitzVarMax_ << ")";
        output.set_status(ersap::EngineStatus::ERROR);
        output.set_description(msg.str());
        std::cerr << "Error: " << msg.str() << std::endl;
        return output;
    }

    if (verbose_) {
        std::cout << "HaidisGluexActor configured successfully" << std::endl;
    }

    return output;
}

ersap::EngineData HaidisGluexActor::execute(ersap::EngineData& input) {
    auto output = ersap::EngineData{};

    executeCallCount_++;

    if (verbose_) {
        std::cout << "\n========================================" << std::endl;
        std::cout << "DEBUG: execute() called - Call #" << executeCallCount_ << std::endl;
        std::cout << "  Input MIME type: " << input.mime_type() << std::endl;
        std::cout << "========================================\n" << std::endl;
    }

    // Expect BYTES input from EjfatReceiverActor.
    if (input.mime_type() != ersap::type::BYTES.mime_type()) {
        output.set_status(ersap::EngineStatus::ERROR);
        output.set_description("Wrong input type: expected BYTES from EjfatReceiverActor, got "
                               + input.mime_type());
        std::cerr << "Error: Expected BYTES input type, got " << input.mime_type() << std::endl;
        errorCount_++;
        return output;
    }

    try {
        const auto& payload = ersap::data_cast<std::vector<std::uint8_t>>(input);
        const std::size_t data_len = payload.size();

        if (verbose_) {
            std::cout << "DEBUG: AFECS event received" << std::endl;
            std::cout << "  payload size: " << data_len << " bytes" << std::endl;
        }

        // Payload layout (produced by EjfatReceiverActor):
        //   [data_id (8 bytes, double)] [N × 20 doubles physics events]
        // Each physics event: [pip E,Px,Py,Pz][pim E,Px,Py,Pz][g1 E,Px,Py,Pz][g2 E,Px,Py,Pz]
        //                     [imass_kfit][imassGG_kfit][kfit_prob][data_id_field]
        constexpr size_t DOUBLES_PER_EVENT = 20;
        constexpr size_t BYTES_PER_EVENT   = DOUBLES_PER_EVENT * sizeof(double);
        constexpr size_t HEADER_BYTES      = sizeof(double); // prepended data_id
        constexpr size_t MIN_PAYLOAD       = HEADER_BYTES + BYTES_PER_EVENT;

        if (verbose_) {
            size_t calculated_events = (data_len > HEADER_BYTES) ? (data_len - HEADER_BYTES) / BYTES_PER_EVENT : 0;
            size_t leftover = (data_len > HEADER_BYTES) ? (data_len - HEADER_BYTES) % BYTES_PER_EVENT : 0;
            std::cout << "  Expected bytes per physics event: " << BYTES_PER_EVENT << std::endl;
            std::cout << "  Calculated physics events in payload: " << calculated_events << std::endl;
            if (leftover > 0) {
                std::cout << "  WARNING: " << leftover << " leftover bytes" << std::endl;
            }
            std::cout << std::endl;
        }

        if (data_len < MIN_PAYLOAD) {
            std::cerr << "Warning: Received " << data_len
                      << " bytes, expected minimum " << MIN_PAYLOAD << " bytes" << std::endl;

            output.set_status(ersap::EngineStatus::ERROR);
            output.set_description("Invalid payload size: " + std::to_string(data_len) +
                                   " bytes, expected minimum " + std::to_string(MIN_PAYLOAD));
            errorCount_++;
            return output;
        }

        // Extract data_id prepended as a double, and compute pointer into the physics-event body.
        double data_id_value = 0.0;
        std::memcpy(&data_id_value, payload.data(), HEADER_BYTES);

        const size_t num_events    = (data_len - HEADER_BYTES) / BYTES_PER_EVENT;
        const size_t leftover_bytes = (data_len - HEADER_BYTES) % BYTES_PER_EVENT;

        if (leftover_bytes > 0 && verbose_) {
            std::cout << "Warning: Payload has " << leftover_bytes
                      << " leftover bytes (not a complete event). Processing "
                      << num_events << " complete events only." << std::endl;
        }

        // Alias payload body as array of doubles. The receiver guarantees
        // native-endian layout, matching the ET-based producer this actor
        // originally consumed from.
        std::vector<double> event_doubles(num_events * DOUBLES_PER_EVENT);
        if (!event_doubles.empty()) {
            std::memcpy(event_doubles.data(),
                        payload.data() + HEADER_BYTES,
                        num_events * BYTES_PER_EVENT);
        }

        // Vector to collect analysis results (2 doubles per passing event: X, Y)
        std::vector<double> analysis_results;

        for (size_t event_idx = 0; event_idx < num_events; ++event_idx) {
            const double* event_data = event_doubles.data() + (event_idx * DOUBLES_PER_EVENT);

            EventData ev;
            ev.pip.E  = event_data[0];
            ev.pip.Px = event_data[1];
            ev.pip.Py = event_data[2];
            ev.pip.Pz = event_data[3];
            ev.pip.mass = M_PIPM;

            ev.pim.E  = event_data[4];
            ev.pim.Px = event_data[5];
            ev.pim.Py = event_data[6];
            ev.pim.Pz = event_data[7];
            ev.pim.mass = M_PIPM;

            ev.g1.E  = event_data[8];
            ev.g1.Px = event_data[9];
            ev.g1.Py = event_data[10];
            ev.g1.Pz = event_data[11];
            ev.g1.mass = 0.0;  // photon

            ev.g2.E  = event_data[12];
            ev.g2.Px = event_data[13];
            ev.g2.Py = event_data[14];
            ev.g2.Pz = event_data[15];
            ev.g2.mass = 0.0;  // photon

            ev.imass_kfit   = event_data[16];
            ev.imassGG_kfit = event_data[17];
            ev.kfit_prob    = event_data[18];
            ev.data_id      = event_data[19];

            if (verbose_) {
                if (num_events > 1) {
                    printSeparator("GluEx Physics Event Data - Event " + std::to_string(event_idx + 1) +
                                   "/" + std::to_string(num_events));
                } else {
                    printSeparator("GluEx Physics Event Data");
                }
                printEventData(ev);
                printSeparator();
            }

            GluexAnalysisResult result = analysis(ev);

            const double X = result.X;
            const double Y = result.Y;
            const bool passes_filter =
                X > dalitzVarMin_ && X < dalitzVarMax_ &&
                Y > dalitzVarMin_ && Y < dalitzVarMax_;

            if (result.pass_event_selection && passes_filter) {
                analysis_results.push_back(result.X);
                analysis_results.push_back(result.Y);
                passedEventCount_++;

                if (verbose_) {
                    std::cout << "Event " << (event_idx + 1) << " PASSED event selection:" << std::endl;
                    std::cout << "  X = " << result.X << std::endl;
                    std::cout << "  Y = " << result.Y << std::endl;
                }
            } else if (verbose_) {
                if (!result.pass_event_selection) {
                    std::cout << "Event " << (event_idx + 1) << " FAILED event selection (not included in output)" << std::endl;
                } else {
                    std::cout << "Event " << (event_idx + 1)
                              << " FAILED Dalitz range filter [" << dalitzVarMin_ << ", " << dalitzVarMax_
                              << "] (X=" << X << ", Y=" << Y << ") (not included in output)" << std::endl;
                }
            }
        }

        if (verbose_ && num_events > 1) {
            std::cout << "Processed " << num_events << " events, "
                      << (analysis_results.size() / 2) << " passed event selection" << std::endl;
        }

        eventCount_++;

        if (verbose_ && eventCount_ % 100 == 0) {
            printEventSummary();
        }

        // Output layout: [data_id][X0][Y0][X1][Y1]...
        // When nothing passes selection, emit an empty array so downstream
        // actors can detect "no data" without special-casing a lone data_id.
        std::vector<double> output_results;
        if (!analysis_results.empty()) {
            output_results.reserve(analysis_results.size() + 1);
            output_results.push_back(data_id_value);
            output_results.insert(output_results.end(),
                                  analysis_results.begin(),
                                  analysis_results.end());
        }

        output.set_data(ersap::type::ARRAY_DOUBLE, output_results);
        output.set_communication_id(input.communication_id());

        if (verbose_) {
            std::cout << "\nDEBUG: Returning from execute() - Call #" << executeCallCount_ << std::endl;
            std::cout << "  Output data type: ARRAY_DOUBLE" << std::endl;
            std::cout << "  data_id: " << data_id_value << std::endl;
            std::cout << "  Output array size: " << output_results.size() << " doubles" << std::endl;
            std::cout << "  Passing events: " << (analysis_results.size() / 2) << std::endl;
            std::cout << "  Total execute calls so far: " << executeCallCount_ << std::endl;
            std::cout << "  Total physics events processed: " << eventCount_ << std::endl;
            std::cout << "  Total passed events: " << passedEventCount_ << std::endl;
            std::cout << "========================================\n" << std::endl;
        }

    } catch (const std::exception& e) {
        output.set_status(ersap::EngineStatus::ERROR);
        output.set_description("Error processing AFECS event: " + std::string(e.what()));
        std::cerr << "Error in HaidisGluexActor: " << e.what() << std::endl;
        errorCount_++;
    }

    return output;
}

ersap::EngineData HaidisGluexActor::execute_group(const std::vector<ersap::EngineData>&) {
    // Group processing not implemented for this actor
    return {};
}

std::vector<ersap::EngineDataType> HaidisGluexActor::input_data_types() const {
    return { ersap::type::BYTES, ersap::type::JSON };
}

std::vector<ersap::EngineDataType> HaidisGluexActor::output_data_types() const {
    return { ersap::type::ARRAY_DOUBLE, ersap::type::JSON };
}

std::set<std::string> HaidisGluexActor::states() const {
    return {}; // Stateless engine
}

std::string HaidisGluexActor::name() const {
    return "HaidisGluexActor";
}

std::string HaidisGluexActor::author() const {
    return "Jefferson Lab";
}

std::string HaidisGluexActor::description() const {
    return "ERSAP actor that consumes reassembled EJFAT events (BYTES from "
           "EjfatReceiverActor) over the AFECS transport and performs eta-meson "
           "Dalitz analysis (η → π+π-π0) with event selection cuts.";
}

std::string HaidisGluexActor::version() const {
    return "1.0.0";
}

// Private helper methods

GluexAnalysisResult HaidisGluexActor::analysis(const EventData& ev) const {
    // Reconstruct π0 from two photons (same as in factored_gluex_analysis.C line 54)
    LorentzVector pi0 = ev.g1 + ev.g2;

    // Compute invariant mass squared for particle pairs (lines 55-57)
    double s_pimpi0 = (ev.pim + pi0).M2();
    double s_pippi0 = (ev.pip + pi0).M2();
    double s_pippim = (ev.pip + ev.pim).M2();

    // Compute Dalitz coordinates using eta meson formulas (lines 59-65)
    double Q = M_ETA - 2*M_PIPM - M_PI0;
    double s_centre = (M_ETA*M_ETA + 2*M_PIPM*M_PIPM + M_PI0*M_PI0) / 3.0;
    double denom = 2.0 * M_ETA * Q;

    GluexAnalysisResult res;
    // X: asymmetry between π-π0 and π+π0
    res.X = std::sqrt(3.0) * (s_pimpi0 - s_pippi0) / denom;
    // Y: deviation of π+π- system from center
    res.Y = -3.0 * (s_pippim - s_centre) / denom;

    // Event selection cuts on kinematic fit quality (lines 66-68)
    res.pass_event_selection = (ev.kfit_prob    >  0.0001 &&
                                ev.imass_kfit   >= 0.45   && ev.imass_kfit   < 0.58 &&
                                ev.imassGG_kfit >  0.1    && ev.imassGG_kfit < 0.15);

    return res;
}

void HaidisGluexActor::printEventData(const EventData& ev) const {
    std::cout << "π+ four-vector: E=" << ev.pip.E
              << ", Px=" << ev.pip.Px
              << ", Py=" << ev.pip.Py
              << ", Pz=" << ev.pip.Pz << std::endl;

    std::cout << "π- four-vector: E=" << ev.pim.E
              << ", Px=" << ev.pim.Px
              << ", Py=" << ev.pim.Py
              << ", Pz=" << ev.pim.Pz << std::endl;

    std::cout << "γ1 four-vector: E=" << ev.g1.E
              << ", Px=" << ev.g1.Px
              << ", Py=" << ev.g1.Py
              << ", Pz=" << ev.g1.Pz << std::endl;

    std::cout << "γ2 four-vector: E=" << ev.g2.E
              << ", Px=" << ev.g2.Px
              << ", Py=" << ev.g2.Py
              << ", Pz=" << ev.g2.Pz << std::endl;

    std::cout << "Kinematic fit results:" << std::endl;
    std::cout << "  - imass_kfit:   " << ev.imass_kfit << " GeV" << std::endl;
    std::cout << "  - imassGG_kfit: " << ev.imassGG_kfit << " GeV" << std::endl;
    std::cout << "  - kfit_prob:    " << ev.kfit_prob << std::endl;
}

void HaidisGluexActor::printEventSummary() const {
    std::cout << "\nHaidisGluexActor Statistics:" << std::endl;
    std::cout << "  Events processed: " << eventCount_ << std::endl;
    std::cout << "  Events passed selection: " << passedEventCount_ << std::endl;
    std::cout << "  Errors encountered: " << errorCount_ << std::endl;
    std::cout << std::endl;
}

void HaidisGluexActor::printSeparator(const std::string& title) const {
    const std::string separator(60, '=');
    std::cout << separator << std::endl;
    if (!title.empty()) {
        std::cout << " " << title << std::endl;
        std::cout << separator << std::endl;
    }
}

} // namespace coda
} // namespace ersap
