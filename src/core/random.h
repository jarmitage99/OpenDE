#pragma once

#include <cstdint>
#include <random>

namespace dx {
    inline uint32_t& randomGeneration()
    {
        static uint32_t generation = 0;
        return generation;
    }

    inline void restartRandomStreams()
    {
        randomGeneration()++;
    }

    inline std::mt19937& seededStream(std::mt19937& generator, uint32_t& generation, uint32_t seed)
    {
        if (generation != randomGeneration()) {
            generation = randomGeneration();
            generator.seed(seed);
        }
        return generator;
    }
}
