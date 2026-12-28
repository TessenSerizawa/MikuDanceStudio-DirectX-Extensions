# MMD v9.32 x64 arithmetic for Bullet 2.75

MikuMikuDance contains Bullet 2.75 as Visual C++ 2008 compiled it. The order in
which that build adds, multiplies and rounds differs from what the unmodified
sources give today. The differences start in the last bit and grow over a few
hundred frames to degrees at the ends of long hair chains.

The files here replace the upstream files of the same name when the
application is configured with `MIKUDANCESTUDIO_MMD_PHYSICS=ON` (the default for
x64). CMake merges them with `../bullet-src` in the build folder;
`../bullet-src` itself stays unmodified, and `verify_sources.py` keeps checking it.
The Conan package is not changed either, and is what x86 builds and
`MIKUDANCESTUDIO_MMD_PHYSICS=OFF` use.

The contents come from commit `819cff3^` of this repository, where a real PMX
model followed the original program stage by stage for 600 frames (see "PMX
long-term physics" in `docs/X64_RECONSTRUCTION.md`, 2026-10-26). Left out are the
changes without effect on x64 results: the separate constraint UID,
class allocators, allocation logging and x86 code in shared headers.

Checks (registered automatically, label `strict_physics_parity`):

* `bullet_kernel_parity`: 1,000 GJK/EPA, 111 box and 200 inertia cases and 4,096
  trigonometry cases against digests taken from the original program.
* `physics_trajectory_reference_digest`: the first 20 frames of a generated PMX model.

These are altered versions of the Bullet sources; the zlib license in
`../LICENSE.txt` applies.
