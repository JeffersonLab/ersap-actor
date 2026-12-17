/*
 * Copyright (c) 2025, Jefferson Science Associates, all rights reserved.
 * See LICENSE.txt file.
 * Thomas Jefferson National Accelerator Facility
 * Experimental Physics Software and Computing Infrastructure Group
 * 12000, Jefferson Ave, Newport News, VA 23606
 * Phone : (757)-269-7100
 *
 * Implementation of HaidisGluexLinkActor for header prepending to ARRAY_DOUBLE
 * @author gurjyan
 * @project ersap-actor
 */

#include "HaidisGluexLinkActor.hpp"
#include <ersap/stdlib/json_utils.hpp>
#include <iostream>
#include <iomanip>
#include <cerrno>
#include <cstring>
#include <cstdint>

// C interface for engine creation
extern "C"
std::unique_ptr<ersap::Engine> create_engine()
{
    return std::make_unique<ersap::coda::HaidisGluexLinkActor>();
}

namespace ersap {
namespace coda {

ersap::EngineData HaidisGluexLinkActor::configure(ersap::EngineData& input) {
    auto output = ersap::EngineData{};
    std::lock_guard<std::mutex> lock(state_mutex_);

    std::cout << "\nDEBUG: HaidisGluexLinkActor::configure() called" << std::endl;
    std::cout << "  Input MIME type: " << input.mime_type() << std::endl;

    // Parse JSON configuration if provided
    if (input.mime_type() == ersap::type::JSON.mime_type()) {
        try {
            auto config = ersap::stdlib::parse_json(input);

            if (!config["verbose"].is_null()) {
                verbose_ = config["verbose"].bool_value();
            }
            if (!config["enable_shmem_write"].is_null()) {
                enable_shmem_write_ = config["enable_shmem_write"].bool_value();
            }
            if (!config["shmem_name"].is_null()) {
                shmem_name_ = config["shmem_name"].string_value();
            }
            if (!config["sem_name"].is_null()) {
                sem_name_ = config["sem_name"].string_value();
            }
            if (!config["shmem_size"].is_null()) {
                shmem_size_ = static_cast<std::size_t>(config["shmem_size"].int_value());
            }
            if (!config["sem_ack_name"].is_null()) {
                sem_ack_name_ = config["sem_ack_name"].string_value();
            }
            if (!config["bunch_size"].is_null()) {
                batch_size_ = config["bunch_size"].int_value();
                if (batch_size_ <= 0) {
                    output.set_status(ersap::EngineStatus::ERROR);
                    output.set_description("bunch_size must be positive, got " + std::to_string(batch_size_));
                    std::cerr << "HaidisGluexLinkActor: bunch_size must be positive." << std::endl;
                    return output;
                }
            }
            if (!config["consumer_retry_sec"].is_null()) {
                consumer_retry_sec_ = config["consumer_retry_sec"].int_value();
                if (consumer_retry_sec_ < 0) {
                    output.set_status(ersap::EngineStatus::ERROR);
                    output.set_description("consumer_retry_sec must be >= 0, got " + std::to_string(consumer_retry_sec_));
                    std::cerr << "HaidisGluexLinkActor: consumer_retry_sec must be >= 0" << std::endl;
                    return output;
                }
            }
            if (!config["consumer_probe_ms"].is_null()) {
                consumer_probe_ms_ = config["consumer_probe_ms"].int_value();
                if (consumer_probe_ms_ < 0) {
                    output.set_status(ersap::EngineStatus::ERROR);
                    output.set_description("consumer_probe_ms must be >= 0, got " + std::to_string(consumer_probe_ms_));
                    std::cerr << "HaidisGluexLinkActor: consumer_probe_ms must be >= 0" << std::endl;
                    return output;
                }
            }
            if (!config["data_id_number"].is_null()) {
                data_id_number_ = config["data_id_number"].int_value();
                if (data_id_number_ <= 0) {
                    output.set_status(ersap::EngineStatus::ERROR);
                    output.set_description("data_id_number must be positive, got " + std::to_string(data_id_number_));
                    std::cerr << "HaidisGluexLinkActor: data_id_number must be positive" << std::endl;
                    return output;
                }
            }

            if (verbose_) {
                std::cout << "HaidisGluexLinkActor configuration:" << std::endl;
                std::cout << "  - verbose:            " << verbose_            << std::endl;
                std::cout << "  - enable_shmem_write: " << enable_shmem_write_ << std::endl;
                std::cout << "  - shmem_name:         " << shmem_name_         << std::endl;
                std::cout << "  - sem_name:           " << sem_name_           << std::endl;
                std::cout << "  - sem_ack_name:       " << sem_ack_name_       << std::endl;
                std::cout << "  - shmem_size:         " << shmem_size_         << std::endl;
                std::cout << "  - bunch_size:         " << batch_size_         << std::endl;
                std::cout << "  - data_id_number:     " << data_id_number_     << std::endl;
                std::cout << "  - consumer_retry_sec: " << consumer_retry_sec_ << std::endl;
                std::cout << "  - consumer_probe_ms:  " << consumer_probe_ms_  << std::endl;
            }

        } catch (const std::exception& e) {
            output.set_status(ersap::EngineStatus::ERROR);
            output.set_description("Error parsing configuration: " + std::string(e.what()));
            std::cerr << "Error parsing HaidisGluexLinkActor configuration: " << e.what() << std::endl;
            return output;
        }
    }

    if (enable_shmem_write_) {
        writer_ = std::make_unique<ShmemWriter>(shmem_name_, shmem_size_, sem_name_, sem_ack_name_);
        if (!writer_->initialize()) {
            writer_.reset();
            output.set_status(ersap::EngineStatus::ERROR);
            output.set_description("Failed to initialize shared memory writer for " + shmem_name_);
            std::cerr << "HaidisGluexLinkActor: Failed to initialize shared memory '" << shmem_name_ << "'" << std::endl;
            return output;
        }
    } else {
        writer_.reset();
    }

    // Initialize per-data-ID batch buffers (reset on every configure call)
    data_buffers_.assign(data_id_number_, std::vector<double>{});
    event_counts_.assign(data_id_number_, 0);
    next_write_attempt_ = std::chrono::steady_clock::time_point{};
    consumer_alive_ = false;

    if (verbose_) {
        std::cout << "HaidisGluexLinkActor configured successfully" << std::endl;
    }

    return output;
}

ersap::EngineData HaidisGluexLinkActor::execute(ersap::EngineData& input) {

    auto output = ersap::EngineData{};

    // ERSAP runs execute() concurrently on pool_size worker threads that share
    // this engine instance; serialize access to the batch buffers, writer and
    // counters. Unsynchronized inserts into data_buffers_ corrupt the heap.
    std::lock_guard<std::mutex> lock(state_mutex_);

    // Gate 1: shmem writing disabled — return empty immediately
    if (!enable_shmem_write_) {
        if (verbose_) {
            std::cout << "Shared memory write disabled (enable_shmem_write=false)" << std::endl;
        }
        std::vector<double> empty;
        output.set_data(ersap::type::ARRAY_DOUBLE, empty);
        return output;
    }

    // Gate 2: writer not ready (initialize() failed or not yet called) — return empty immediately
    if (!writer_) {
        std::cerr << "HaidisGluexLinkActor: shared memory writer not ready; "
                     "skipping event " << eventCount_ << std::endl;
        std::vector<double> empty;
        output.set_data(ersap::type::ARRAY_DOUBLE, empty);
        return output;
    }

    // Increment execute call counter
    executeCallCount_++;

    // Debug: Log execute() call information
    if (verbose_) {
        std::cout << "\n========================================" << std::endl;
        std::cout << "DEBUG: HaidisGluexLinkActor::execute() called - Call #" << executeCallCount_ << std::endl;
        std::cout << "  Input MIME type: " << input.mime_type() << std::endl;
        std::cout << "  Writer initialized: YES" << std::endl;
        std::cout << "========================================\n" << std::endl;
    }

    // Verify input data type - expecting ARRAY_DOUBLE
    if (input.mime_type() != ersap::type::ARRAY_DOUBLE.mime_type()) {
        output.set_status(ersap::EngineStatus::ERROR);
        output.set_description("Wrong input type: expected ARRAY_DOUBLE, got " + input.mime_type());
        std::cerr << "Error: Expected ARRAY_DOUBLE input type, got " << input.mime_type() << std::endl;
        return output;
    }

    try {
        // Extract input data as vector of doubles
        auto& in = ersap::data_cast<std::vector<double>>(input);

        // Empty input is the upstream "no events passed selection" signal — not an
        // error. Pass an empty array through silently and move on.
        if (in.empty()) {
            std::vector<double> empty;
            output.set_data(ersap::type::ARRAY_DOUBLE, empty);
            eventCount_++;
            return output;
        }

        // Extract data_id from the first element, then copy the remainder into data
        const std::uint16_t data_id = static_cast<std::uint16_t>(in[0]);
        std::vector<double> data(in.begin() + 1, in.end());

        // Compute size metrics
        const std::size_t num_doubles = data.size();

        // Reject only truly malformed payloads (odd number of doubles after the
        // data_id header). Silently truncating would desync shmem writes from the
        // ERSAP pass-through and let a batch slot be consumed by data that was
        // never fully published.
        if ((num_doubles % 2) != 0) {
            droppedEventCount_++;
            std::cerr << "HaidisGluexLinkActor: malformed event dropped (data_id="
                      << data_id << ", doubles=" << num_doubles
                      << ", leftover=" << (num_doubles % 2)
                      << ", event=" << eventCount_ << ")" << std::endl;
            output.set_status(ersap::EngineStatus::WARNING);
            output.set_description("Malformed input: expected 2-divisible payload");
            std::vector<double> empty;
            output.set_data(ersap::type::ARRAY_DOUBLE, empty);
            eventCount_++;
            return output;
        }

        const std::uint32_t duplet_count = static_cast<std::uint32_t>(num_doubles / 2);

        // Validate data_id against configured range (data IDs are zero-based)
        if (static_cast<int>(data_id) >= data_id_number_) {
            output.set_status(ersap::EngineStatus::ERROR);
            output.set_description("data_id " + std::to_string(data_id) +
                                   " out of range [0, " + std::to_string(data_id_number_) + ")");
            std::cerr << "HaidisGluexLinkActor: data_id " << data_id
                      << " >= data_id_number " << data_id_number_
                      << ", dropping event " << eventCount_ << std::endl;
            return output;
        }

        // Accumulate the (now-validated) whole payload into the per-data-ID buffer
        auto& buffer = data_buffers_[data_id];
        buffer.insert(buffer.end(), data.begin(), data.end());
        event_counts_[data_id]++;

        if (verbose_) {
            std::cout << "  Batch state: data_id=" << data_id
                      << " events=" << event_counts_[data_id]
                      << "/" << batch_size_
                      << " buffered_doubles=" << buffer.size() << std::endl;
        }

        // Write to shared memory when the batch for this data_id is complete
        if (event_counts_[data_id] >= batch_size_) {
            const std::uint32_t batch_duplet_count = static_cast<std::uint32_t>(buffer.size() / 2);
            const std::vector<uint32_t> dims = {batch_duplet_count, 2};

            // Guard: accumulated batch must fit within the configured shared memory region
            const std::size_t payload_bytes = buffer.size() * sizeof(double);
            if (payload_bytes > shmem_size_) {
                std::cerr << "HaidisGluexLinkActor: batch payload (" << payload_bytes
                          << " bytes) exceeds shmem_size (" << shmem_size_
                          << " bytes), dropping batch for data_id " << data_id << std::endl;
                buffer.clear();
                event_counts_[data_id] = 0;
                droppedBatchCount_++;
            } else if (std::chrono::steady_clock::now() < next_write_attempt_) {
                // Consumer back-off: a recent write timed out, so no reader is
                // acknowledging. Drop without waiting instead of blocking every
                // call for WRITE_TIMEOUT_SEC, which backs up the whole pipeline.
                buffer.clear();
                event_counts_[data_id] = 0;
                droppedBatchCount_++;
                std::vector<double> empty;
                output.set_data(ersap::type::ARRAY_DOUBLE, empty);
                eventCount_++;
                return output;
            } else if (!writer_->write_data(buffer, 2, dims, data_id,
                                            // Until a consumer is confirmed, only probe briefly so a
                                            // missing consumer never stalls the pipeline (and the
                                            // workers waiting on state_mutex_) for WRITE_TIMEOUT_SEC.
                                            consumer_alive_ ? -1 : consumer_probe_ms_)) {
                const int saved_errno = errno;
                buffer.clear();
                event_counts_[data_id] = 0;
                if (saved_errno == ETIMEDOUT) {
                    const bool was_alive = consumer_alive_;
                    consumer_alive_ = false;
                    droppedBatchCount_++;
                    next_write_attempt_ = std::chrono::steady_clock::now()
                                        + std::chrono::seconds(consumer_retry_sec_);
                    if (was_alive) {
                        std::cerr << "HaidisGluexLinkActor: write_data timed out after "
                                  << ShmemWriter::WRITE_TIMEOUT_SEC << "s, dropping batch for data_id "
                                  << data_id << " (event " << eventCount_ << "); consumer stopped "
                                  << "acknowledging, dropping batches and probing every "
                                  << consumer_retry_sec_ << "s (dropped so far: "
                                  << droppedBatchCount_ << ")" << std::endl;
                    } else {
                        std::cerr << "HaidisGluexLinkActor: no shared-memory consumer acknowledging "
                                  << "(probe " << consumer_probe_ms_ << " ms); dropping batches, next probe in "
                                  << consumer_retry_sec_ << "s (dropped so far: "
                                  << droppedBatchCount_ << ")" << std::endl;
                    }
                    std::vector<double> empty;
                    output.set_data(ersap::type::ARRAY_DOUBLE, empty);
                    eventCount_++;
                    return output;
                }
                writeFailureCount_++;
                consecutiveFailures_++;
                std::cerr << "HaidisGluexLinkActor: write_data failed for data_id " << data_id
                          << " (event " << eventCount_ << ", consecutive failures: "
                          << consecutiveFailures_ << ")" << std::endl;
                if (consecutiveFailures_ >= 3) {
                    output.set_status(ersap::EngineStatus::WARNING);
                    output.set_description("Shared memory write failing persistently (failures: " +
                                         std::to_string(consecutiveFailures_) + ")");
                }
            } else {
                consecutiveFailures_ = 0;
                if (!consumer_alive_) {
                    std::cout << "HaidisGluexLinkActor: shared-memory consumer is acknowledging; "
                                 "resuming writes (dropped while absent: "
                              << droppedBatchCount_ << ")" << std::endl;
                    consumer_alive_ = true;
                }
                if (verbose_) {
                    std::cout << "  BATCH FLUSHED: data_id=" << data_id
                              << " doubles_written=" << buffer.size()
                              << " duplets=" << batch_duplet_count
                              << " (batch_size=" << batch_size_ << ")" << std::endl;
                }
                buffer.clear();
                event_counts_[data_id] = 0;
            }
        }

        // Print received data if verbose
        if (verbose_) {
            printReceivedData(data);
        }

        // Update statistics
        eventCount_++;

        if (verbose_ && eventCount_ % 100 == 0) {
            std::cout << "\nHaidisGluexLinkActor Statistics:" << std::endl;
            std::cout << "  Events processed:     " << eventCount_ << std::endl;
            std::cout << "  Dropped (malformed):  " << droppedEventCount_ << std::endl;
            std::cout << "  Write failures:       " << writeFailureCount_ << std::endl;
            std::cout << "  Consecutive failures: " << consecutiveFailures_ << std::endl;
            std::cout << "  Dropped batches:      " << droppedBatchCount_ << std::endl;
        }

        // Pass current event's data through to downstream actors (data_id stripped)
        output.set_data(ersap::type::ARRAY_DOUBLE, data);

        // Debug: Log output summary
        if (verbose_) {
            std::cout << "\nDEBUG: HaidisGluexLinkActor::execute() returning - Call #" << executeCallCount_ << std::endl;
            std::cout << "  Received " << num_doubles << " doubles" << std::endl;
            std::cout << "  Duplet count: " << duplet_count << std::endl;
            std::cout << "  Output data type: ARRAY_DOUBLE" << std::endl;
            std::cout << "  Total execute calls so far: " << executeCallCount_ << std::endl;
            std::cout << "  Total events processed: " << eventCount_ << std::endl;
            std::cout << "  Write failures: " << writeFailureCount_ << std::endl;
            std::cout << "========================================\n" << std::endl;
        }

    } catch (const std::exception& e) {
        output.set_status(ersap::EngineStatus::ERROR);
        output.set_description("Error processing input: " + std::string(e.what()));
        std::cerr << "Error in HaidisGluexLinkActor: " << e.what() << std::endl;
    }

    return output;
}

ersap::EngineData HaidisGluexLinkActor::execute_group(const std::vector<ersap::EngineData>&) {
    // Group processing not implemented for this actor
    return {};
}

std::vector<ersap::EngineDataType> HaidisGluexLinkActor::input_data_types() const {
    return { ersap::type::ARRAY_DOUBLE, ersap::type::JSON };
}

std::vector<ersap::EngineDataType> HaidisGluexLinkActor::output_data_types() const {
    return { ersap::type::ARRAY_DOUBLE };
}

std::set<std::string> HaidisGluexLinkActor::states() const {
    return {}; // No externally-named states (batch buffers are internal actor state)
}

std::string HaidisGluexLinkActor::name() const {
    return "HaidisGluexLinkActor";
}

std::string HaidisGluexLinkActor::author() const {
    return "Jefferson Lab";
}

std::string HaidisGluexLinkActor::description() const {
    return "ERSAP actor that receives ARRAY_DOUBLE from HaidisGluexActor (duplets: value1, "
           "value2), writes data to shared memory (if enabled), and passes the data "
           "through to downstream actors unchanged.";
}

std::string HaidisGluexLinkActor::version() const {
    return "1.0.0";
}

void HaidisGluexLinkActor::printReceivedData(const std::vector<double>& data) const {
    size_t num_doubles = data.size();
    size_t size_bytes = num_doubles * sizeof(double);
    size_t duplet_count = num_doubles / 2;

    std::cout << "\n========================================" << std::endl;
    std::cout << "HaidisGluexLinkActor: Received Data" << std::endl;
    std::cout << "========================================" << std::endl;
    std::cout << "Received " << num_doubles << " doubles (" << size_bytes << " bytes)" << std::endl;
    std::cout << "Number of duplets: " << duplet_count << std::endl;

    if (num_doubles == 0) {
        std::cout << "(Empty input)" << std::endl;
    } else {
        std::cout << "\nDuplet data (value1, value2):" << std::endl;

        // Print duplets (2 doubles per row)
        for (size_t i = 0; i < duplet_count; ++i) {
            size_t idx = i * 2;
            std::cout << "  Duplet " << (i + 1) << ": "
                      << "value1=" << std::fixed << std::setprecision(6) << data[idx] << ", "
                      << "value2=" << data[idx + 1] << std::endl;
        }

        // Print any leftover values
        size_t leftover = num_doubles % 2;
        if (leftover > 0) {
            size_t idx = duplet_count * 2;
            std::cout << "  Leftover values: ";
            for (size_t i = 0; i < leftover; ++i) {
                std::cout << data[idx + i];
                if (i < leftover - 1) std::cout << ", ";
            }
            std::cout << std::endl;
        }
    }

    std::cout << "========================================" << std::endl;
}
} // namespace coda
} // namespace ersap
