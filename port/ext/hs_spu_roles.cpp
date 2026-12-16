// What each piece of Heavenly Sword's SPU code is for, by name.
//
// The runtime knows the game's SPU programs only by numbers: a job module by
// the first word of its code (its "signature"), a lifted module by a hash of
// its bytes (jobmod_<hash>_e<entry>), an SPU ELF by an image id. This file is
// the one place in the code that ties those numbers to roles:
//   - it gives the SDK's job runner a label per job module, so its logs print
//     "updateskin 42709A02" instead of the bare signature;
//   - it prints the whole table once at startup ("[spu-roles] ..."), so any
//     log can be read without looking the numbers up.
// The old ids stay in the table (and beside every label in the logs), so
// nothing that was keyed on them is lost.
//
// The bookkeeping list, with the evidence and how sure each entry is, is
// docs/spu_roles.md. Keep the two in step. Rule (Russ): only a confirmed role
// becomes a label; a guess stays a guess in the doc.
//
// Where the names come from: the EBOOT carries the game's own module table at
// 0x00F1978C -- 11 entries of {module EA, size, file name} -- and the animation
// module sits in the GpAnimator table at 0x00F42590. The SPU ELFs carry their
// build names in a SPUNAME note.
#include "port_extension.h"
#include <cstdint>
#include <cstdio>

extern "C" void wwsjob_set_module_label(uint32_t sig, const char* label);   // ps3recomp wwsjob_native.c

namespace {

struct JobModule {
    uint32_t    sig;       // first word of the module (LS 0x4000): what the logs printed before
    const char* lift_id;   // the lifted code: port/spu_extra/jobmods/jobmod_<lift_id>/
    uint32_t    ea;        // where the module sits in the EBOOT
    const char* game_name; // the game's own file name for it (module table at 0x00F1978C)
    const char* label;     // the role label used in logs
    const char* role;      // one line for the startup table
    const char* gpu;       // GPU-move sheet (docs/spu_roles.md): could this job run on the GPU?
};

// The 12 job modules of SPURS workload 0 (the WWS job manager).
const JobModule k_job_modules[] = {
    { 0x42D88E02u, "b2bca4270516_e0040", 0x10065600u, "(GpAnimator table)",     "anim",
      "character animation: evaluates the animation trees into joint transforms",
      "last: fits, but the CPU needs the joints the same frame (soldiers first)" },
    { 0x42C01A02u, "7e05bf1b10ed_eEA78", 0x1009D780u, "army_spu_ps3.mod",       "army",
      "the prologue/King army: one small job per index (likely per battalion), hands out the army2/army3 jobs",
      "no: crowd logic the CPU reads" },
    { 0x423DC202u, "f1c0f81adb70_e8BD8", 0x100AC600u, "army2_spu_ps3.mod",      "army2",
      "army, second job: one battalion's soldiers a job (likely their movement; writes its slice of the unit array)",
      "no: crowd logic the CPU reads" },
    { 0x4242AE02u, "00ca79eb6add_e6840", 0x100B5580u, "army3_spu_ps3.mod",      "army3",
      "army, third job, once a frame: writes the soldier list, 16 bytes a soldier (guess: the list they are drawn from)",
      "no (its soldier list would feed GPU instancing if the soldiers move)" },
    { 0x43754202u, "f5715cfdd695_e8068", 0x100BC000u, "bren_spu_ps3.mod",       "batchrend",
      "batch renderer: writes the draw commands for batched objects (the army)",
      "no: it writes the draw commands" },
    { 0x423B8402u, "925bbb868be3_e25B0", 0x100D9280u, "bs_spu_ps3.mod",         "blendshape",
      "blend shapes: facial animation (morphs the face vertices in place, in GPU-visible memory)",
      "fits cleanly (vertex buffer in, vertex buffer out); nothing to gain (0.14 ms a frame)" },
    { 0x42DDB402u, "aff836ee08f2_e3578", 0x100DBB80u, "clipper_spu_ps3.mod",    "clipper",
      "visibility culling: 64 objects a job against the camera frustum and the shadow-map splits",
      "no: fits, but the result is read back every frame" },
    { 0x43E2EA02u, "56273c8e9287_e17E0", 0x100DF380u, "flags_spu_ps3.mod",      "flags",
      "cloth: flags and banners (wind, soft-body solver)",
      "YES, first: pure in/out (traced), vertices into GPU-visible memory; only a bounding box comes back" },
    { 0x43069402u, "ff97d32a8bf5_e48E0", 0x100E0D80u, "hair_spu_ps3.mod",       "hair",
      "hair and other dangling chains (Nariko's hair, sleeves, tassels); writes the chain joints into the skeleton",
      "no: tiny, and it writes joints, not vertices" },
    { 0x427BA002u, "3a8ceb08ce63_e7FD8", 0x100E5900u, "renderer_spu_ps3.mod",   "renderer",
      "SPU renderer: writes the draw commands for the scene's objects",
      "no: it writes the draw commands" },
    { 0x42709A02u, "1c523b916040_e1AD0", 0x10102B00u, "updateskin_spu_ps3.mod", "updateskin",
      "skinning: the bone matrices every skinned mesh is drawn with",
      "not alone: per-vertex skinning is already on the GPU; native CPU version exists (HS_SKIN_NATIVE=1, opt-in)" },
    { 0x437DD802u, "772932e575cf_e21B8", 0x10104800u, "water_spu_ps3.mod",      "water",
      "water surfaces (waves, buoys): a grid of surface points; as shipped 16 points and no waves (Whiptail fight)",
      "no: traced, nothing to move (16 points, no vertex buffer, 0.13 ms a frame)" },
};

struct SpuProgram {
    int         image_id;  // the id the runtime logs ("image=", "img=")
    const char* lift_id;   // generated_spu/spu_<lift_id>... (first 8 hex digits of the SHA-256)
    uint32_t    ea;
    const char* build_name;// SPUNAME note inside the ELF
    const char* label;
    const char* role;
};

// The SPU ELFs and the job manager itself.
const SpuProgram k_spu_programs[] = {
    { 1342177281, "pm_1009A900", 0x1009A900u, "(WWS job manager)",                "jobmanager",
      "SPURS workload 0: hands the job modules above to the SPUs (replaced natively: WWSJOB_NATIVE)" },
    { 387616796,  "71a901c9",    0x10076900u, "spu/rel/physics_collide_spu_ps3",  "havok-collide",
      "Havok physics, collision narrow phase: tree queries, collision agents (SPURS task, taskset 0x1BC0F200)" },
    { 269284738,  "00cf582e",    0x10207C00u, "hkspursintegrate_spu_gcc_release", "havok-integrate",
      "Havok physics, solver: build Jacobians, solve, integrate, export (SPURS task, taskset 0x1BC0F200)" },
    { 322471146,  "33884ea3",    0x10108980u, "PS3_SPU_Release/fmodex_spu.elf",   "audio-mixer",
      "FMOD Ex mixer: resamples and mixes every sound, has its own MPEG and IMA ADPCM decoders (raw SPU thread group \"FMOD mixer\")" },
};

void on_start(const char*)
{
    std::fprintf(stderr, "[spu-roles] SPU job modules (label = signature, lifted id, the game's name: role)\n");
    for (const JobModule& m : k_job_modules)
        std::fprintf(stderr, "[spu-roles]   %-10s = %08X jobmod_%s %s: %s [GPU: %s]\n",
                     m.label, (unsigned)m.sig, m.lift_id, m.game_name, m.role, m.gpu);
    std::fprintf(stderr, "[spu-roles] SPU programs (label = image id, lifted id, build name: role)\n");
    for (const SpuProgram& p : k_spu_programs)
        std::fprintf(stderr, "[spu-roles]   %-15s = image %d %s %s: %s\n",
                     p.label, p.image_id, p.lift_id, p.build_name, p.role);
}

int register_roles()
{
    for (const JobModule& m : k_job_modules) wwsjob_set_module_label(m.sig, m.label);
    PortExtensionCallbacks c{};
    c.start = on_start;
    return port_extension_register(&c);
}
const int s_registered = register_roles();

}  // namespace
