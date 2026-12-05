#include "dxil_rewriter.hpp"
#include <cstdio>
#include <vector>
#include <fstream>

int main(int argc, char* argv[]) {
    const char* input_path = argc > 1 ? argv[1] : "C:/Users/acidz/AppData/Local/Temp/osb_layer1/wave64_complex.dxil";

    FILE* f = fopen(input_path, "rb");
    if (!f) {
        printf("Could not open input file\n");
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    std::vector<uint8_t> container(size);
    fread(container.data(), 1, size, f);
    fclose(f);

    // Use the internal functions to extract bitcode
    auto [bitcode, bitcode_size] = dxil::FindShaderBitcode(container.data(), container.size());

    if (!bitcode || bitcode_size == 0) {
        printf("No bitcode found\n");
        return 1;
    }

    printf("Bitcode at offset %zu, size %zu\n", bitcode - container.data(), bitcode_size);

    // Dump first 512 bytes of bitcode
    printf("\nFirst 512 bytes of bitcode:\n");
    for (size_t i = 0; i < 512 && i < bitcode_size; ++i) {
        if (i % 16 == 0) printf("%04zX: ", i);
        printf("%02X ", bitcode[i]);
        if (i % 16 == 15) printf("\n");
    }
    printf("\n");

    // Search for patterns
    printf("\nSearching for zigzag 128 (i32 64): ");
    for (size_t i = 0; i + 1 < bitcode_size; ++i) {
        // VBR6 encoding of 128: continuation=1, data=0 (first chunk), continuation=0, data=4 (second chunk) = 0x80 0x04
        if (bitcode[i] == 0x80 && bitcode[i+1] == 0x04) {
            printf("Found at offset %zu\n", i);
        }
    }

    printf("Searching for zigzag 64 (i32 32): ");
    for (size_t i = 0; i + 1 < bitcode_size; ++i) {
        // VBR6 encoding of 64: continuation=0, data=32 = 0x20 (since 64 < 32? No, 64 needs 2 chunks: 64 = 0x40, VBR6: continuation=1, data=0 (0x80), continuation=0, data=2 (0x02) = 0x80 0x02
        if (bitcode[i] == 0x80 && bitcode[i+1] == 0x02) {
            printf("Found at offset %zu\n", i);
        }
    }

    // Search for metadata kind 11 (VBR6 = 11 = 0x0B)
    printf("Searching for metadata kind 11 (0x0B): ");
    for (size_t i = 0; i < bitcode_size; ++i) {
        if (bitcode[i] == 0x0B) {
            printf("Found at offset %zu\n", i);
        }
    }

    return 0;
}