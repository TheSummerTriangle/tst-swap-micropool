// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/persistence.hpp"

#include <cstdint>
#include <filesystem>
#include <future>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

using namespace tst::micropool;

std::string temp_db_path() {
    return (fs::temp_directory_path() / "mp_persistence_test.db").string();
}

void cleanup_db(const std::string& path) {
    fs::remove(path);
    fs::remove(path + "-wal");
    fs::remove(path + "-shm");
}

int main() {
    std::cout << "Testing Persistence basic functionality..." << std::endl;
    
    const std::string db_path = temp_db_path();
    cleanup_db(db_path);
    
    {
        PersistenceConfig config;
        config.database_path = db_path;
        config.wal_mode = true;
        config.synchronous_full = true;
        config.integrity_check_on_open = true;
        
        Persistence persistence(std::move(config));
        auto recovery = persistence.initialize();
        
        if (recovery.status != RecoveryStatus::clean_start) {
            std::cerr << "Expected clean_start, got " << static_cast<int>(recovery.status) << std::endl;
            cleanup_db(db_path);
            return 1;
        }
        
        std::cout << "Persistence initialized successfully" << std::endl;
        std::cout << "  Nonce epoch: " << recovery.nonce_epoch.epoch << std::endl;
        std::cout << "  Next sequence: " << recovery.nonce_epoch.next_sequence << std::endl;
        
        // Test nonce epoch persistence
        auto epoch_before = persistence.current_nonce_epoch();
        auto seq_before = persistence.next_nonce_sequence();
        std::cout << "  Initial epoch: " << epoch_before << ", sequence: " << seq_before << std::endl;
        
        // Submit a nonce epoch reservation
        std::promise<bool> promise;
        auto future = promise.get_future();
        PersistenceCommand cmd;
        cmd.type = PersistenceCommandType::reserve_nonce_epoch;
        cmd.new_epoch = 42;
        cmd.first_sequence = 100;
        cmd.completion = [&](bool success, std::string error) {
            if (!success) std::cerr << "Reserve epoch failed: " << error << std::endl;
            promise.set_value(success);
        };
        
        if (!persistence.submit_command(std::move(cmd))) {
            std::cerr << "Failed to submit reserve_nonce_epoch command" << std::endl;
            cleanup_db(db_path);
            return 1;
        }
        
        // Poll for completion
        for (int i = 0; i < 100; ++i) {
            persistence.poll_completions();
            if (future.wait_for(std::chrono::milliseconds(10)) == std::future_status::ready) break;
        }
        
        if (!future.get()) {
            std::cerr << "Nonce epoch reservation failed" << std::endl;
            cleanup_db(db_path);
            return 1;
        }
        
        std::cout << "Nonce epoch reserved successfully" << std::endl;
        
        // Checkpoint
        std::cout << "Submitting checkpoint command..." << std::endl;
        std::promise<bool> checkpoint_promise;
        auto checkpoint_future = checkpoint_promise.get_future();
        PersistenceCommand checkpoint_cmd;
        checkpoint_cmd.type = PersistenceCommandType::checkpoint;
        checkpoint_cmd.completion = [&](bool success, std::string error) {
            if (!success) std::cerr << "Checkpoint failed: " << error << std::endl;
            checkpoint_promise.set_value(success);
        };
        
        if (!persistence.submit_command(std::move(checkpoint_cmd))) {
            std::cerr << "Failed to submit checkpoint command" << std::endl;
            cleanup_db(db_path);
            return 1;
        }
        
        // Poll for completion
        for (int i = 0; i < 100; ++i) {
            persistence.poll_completions();
            if (checkpoint_future.wait_for(std::chrono::milliseconds(10)) == std::future_status::ready) break;
        }
        
        if (!checkpoint_future.get()) {
            std::cerr << "Checkpoint failed" << std::endl;
            cleanup_db(db_path);
            return 1;
        }
        
        std::cout << "Checkpoint successful" << std::endl;
        
        // Get metrics
        auto metrics = persistence.metrics();
        std::cout << "Metrics: healthy=" << metrics.healthy 
                  << ", schema_version=" << metrics.schema_version
                  << ", db_size=" << metrics.database_size_bytes
                  << ", wal_size=" << metrics.wal_size_bytes
                  << ", epoch=" << metrics.current_nonce_epoch
                  << ", high_water=" << metrics.allocation_high_water_mark << std::endl;
        
        // Shutdown
        persistence.shutdown();
        persistence.poll_completions();
    }
    
    // Test recovery after restart
    {
        PersistenceConfig config;
        config.database_path = db_path;
        config.wal_mode = true;
        config.synchronous_full = true;
        config.integrity_check_on_open = true;
        
        Persistence persistence(std::move(config));
        auto recovery = persistence.initialize();
        
        if (recovery.status != RecoveryStatus::recovered_from_crash) {
            std::cerr << "Expected recovered_from_crash, got " << static_cast<int>(recovery.status) << std::endl;
            cleanup_db(db_path);
            return 1;
        }
        
        std::cout << "Recovery successful:" << std::endl;
        std::cout << "  Status: " << static_cast<int>(recovery.status) << std::endl;
        std::cout << "  Nonce epoch: " << recovery.nonce_epoch.epoch << std::endl;
        std::cout << "  Next sequence: " << recovery.nonce_epoch.next_sequence << std::endl;
        
        // New behavior: on recovery, a NEW epoch is reserved (disjoint nonce allocation)
        // Original epoch was 42, so recovered epoch should be 43 with sequence 1
        if (recovery.nonce_epoch.epoch != 43 || recovery.nonce_epoch.next_sequence != 1) {
            std::cerr << "Nonce epoch not correctly reserved for disjoint allocation! Got epoch=" 
                      << recovery.nonce_epoch.epoch << ", seq=" << recovery.nonce_epoch.next_sequence << std::endl;
            cleanup_db(db_path);
            return 1;
        }
        
        auto metrics = persistence.metrics();
        std::cout << "Recovery metrics: healthy=" << metrics.healthy 
                  << ", recovery_status=" << metrics.recovery_status
                  << ", recovery_latency_ms=" << metrics.recovery_latency_ms << std::endl;
        
        persistence.shutdown();
        persistence.poll_completions();
    }
    
    cleanup_db(db_path);
    std::cout << "All persistence tests passed!" << std::endl;
    return 0;
}