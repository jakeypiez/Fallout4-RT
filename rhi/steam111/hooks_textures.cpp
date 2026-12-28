// Steam 1.11.240.0. Only the preloaded, contiguous texture path uses
// f4rhi's zlib workers. The file-backed path stays with the game's reader.
#include "f4rt_common.h"
#include <atomic>

namespace {
struct Chunk {
    uint64_t offset;
    uint32_t packed, size;
    uint16_t mipFirst, mipLast;
    uint32_t pad;
};
static_assert(sizeof(Chunk) == 24);
using Ahead = void(__cdecl*)(const void*, const Chunk*, const unsigned*, unsigned, unsigned);
using Done = void(__cdecl*)(const void*);
using Inflate = int(__cdecl*)(const void*, const Chunk*, const unsigned*, unsigned, unsigned, void*);
Ahead ahead = nullptr;
Done done = nullptr;
Inflate inflate = nullptr;
std::atomic<bool> active{false};

template <typename T> T readField(uintptr_t p, unsigned offset) {
    T value;
    memcpy(&value, reinterpret_cast<const void*>(p + offset), sizeof value);
    return value;
}

// Check the format and the output allocation before handing anything off.
// Streamed array slices, uncompressed records and other codecs use the game.
struct Texture {
    const uint8_t* input;
    const Chunk* chunks;
    const unsigned* sizes;
    unsigned count, first, last;
    size_t bytes() const {
        if (!input || !chunks || !sizes || first > last || last >= count || last >= 8) return 0;
        size_t packed=0, expanded=0;
        for (unsigned i=first; i<=last; ++i) {
            const Chunk& c=chunks[i];
            if (c.packed < 6 || !c.size || c.size != sizes[i]) return 0;
            packed += c.packed;
            expanded += c.size;
            if (packed > (128ull<<20) || expanded > (256ull<<20)) return 0;
        }
        // f4rhi validates each actual zlib stream and its checksum.
        if (input[0] != 0x78 || ((input[0]<<8) + input[1]) % 31 != 0) return 0;
        return packed;
    }
};

void ReadBatch(safetyhook::Context& c) {
    if (!active) return;
    uintptr_t p=c.r13;
    for (int i=0; p && i<128; ++i, p=readField<uintptr_t>(p,0xb8)) {
        if (readField<uint32_t>(p,0x100) < readField<uint32_t>(p,0x104) ||
            readField<uint32_t>(p,0x10c)==1) continue;
        const Texture t{readField<const uint8_t*>(p,0xe8),
            reinterpret_cast<const Chunk*>(p+readField<uint16_t>(p,0x10)),
            reinterpret_cast<const unsigned*>(p+0x88),
            readField<uint8_t>(p,0xe),readField<uint16_t>(p,0x108),readField<uint16_t>(p,0x10a)};
        if (t.bytes()) ahead(t.input,t.chunks,t.sizes,t.first,t.last);
    }
}
void FinishRead(safetyhook::Context& c) {
    if (active) done(readField<const void*>(c.r13,0xe8));
}
void ReadMips(safetyhook::Context& c) {
    if (!active || !c.rdi) return;
    const Texture t{readField<const uint8_t*>(c.r14,0),readField<const Chunk*>(c.rbx,8),
        readField<const unsigned*>(c.rbx,0x10),readField<unsigned>(c.rbx,0x40),
        readField<unsigned>(c.rbx,0x4c),readField<unsigned>(c.rbx,0x50)};
    const auto length=t.bytes();
    if (!length || !inflate(t.input,t.chunks,t.sizes,t.first,t.last,reinterpret_cast<void*>(c.rdi))) return;
    *reinterpret_cast<const uint8_t**>(c.r14+8) = t.input + length;
    *reinterpret_cast<unsigned*>(c.rbx+0x44) = t.last + 1;
    c.rsi = (c.rsi & ~uintptr_t(0xff)) | 1;
    c.rip = g_exe + 0x017C6D44;
}
}

void InstallTextureHooks() {
    ahead=ResolveRhi<Ahead>("F4RHI_TexAhead");
    done=ResolveRhi<Done>("F4RHI_TexAheadDone");
    inflate=ResolveRhi<Inflate>("F4RHI_TexInflate");
    if (!ahead || !done || !inflate) return;
    const uint8_t batch[]={0x4c,0x8b,0xbd,0x40,0x01,0x00,0x00};
    const uint8_t finish[]={0x49,0x8b,0xbd,0xe8,0,0,0,0x48,0x83,0xef,0x10};
    const uint8_t read[]={0x40,0xb6,1,0x41,0x3b,0xd0,0x73,0x23};
    const uint8_t epilogue[]={0x48,0x8b,0x6c,0x24,0x48,0x40,0x0f,0xb6,0xc6};
    // No asynchronous read may outlive the matching game's buffer.
    active = CheckBytes(0x017C6D44, epilogue, sizeof epilogue, "Texture::Return") &&
        AddMidHook(0x017CEF10,finish,sizeof finish,FinishRead,"Texture::Done") &&
        AddMidHook(0x017C6C60,read,sizeof read,ReadMips,"Texture::ReadMips") &&
        AddMidHook(0x017CECB3,batch,sizeof batch,ReadBatch,"Texture::Batch");
}
