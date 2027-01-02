# OpenGL on Metal (`src/mgl`)

Apple's OpenGL is itself a layer on Metal. At the resolutions people play at,
the GPU-heavy games (BioShock Infinite, Portal, Portal 2, Grid 2, DiRT 3) are
limited by the GPU, and part of that GPU time is spent on things only the GL
layer decides: where a render pass ends, what is loaded into and stored from
tile memory, how a clear is done, and when a command buffer is submitted.
`src/mgl` is our own implementation of the GL the guests call, written on
Metal, so those decisions are ours.

## Where it sits

Every GL call a guest makes already reaches a bridge (`gl_generated.h`,
`gl.c`, `gl_more.c`). A context is either an Apple GL context or an mgl
context, chosen when it is created; `bridge_dispatch` sends a graphics import
to the mgl table when the calling thread's current context is an mgl one.
Nothing about a context switches backend once created, and an mgl context
never calls Apple's GL.

The guest's CGL, AGL and NSOpenGL objects keep working as now. An mgl context
still owns a small Apple CGL context as its carrier, so AppKit, the guest's
NSOpenGLContext and our existing context records (`cgl.m`) are unchanged; the
carrier is made current as before, and only rendering goes to mgl. On screen,
an mgl context draws into a CAMetalLayer in a view placed where the GL surface
would be; headless, into an offscreen texture.

Selection: on arm64 every context renders through mgl unless `S32_MGL=0`
(Apple's GL for everything) or `S32_MGL=1` (core profile contexts only).
Tessellated draws are dropped.

Other paths into GL:

- `glDrawPixels`, `glBitmap` and `glCopyPixels` (`pixels.m`) are drawn as polygons in window
  coordinates, those of depths and stencils too.
- GLU (`glu.m`): the host's library calls GL through the function table of the current CGL context.
  While a GLU function runs, the entries it uses lead to mgl.
- CoreVideo textures (`cvtextures.m`), which QuickTime texture contexts give out too, have a
  second texture in mgl with the same pixels. An IOSurface is used as a Metal texture directly.
- Surface textures (`aglSurfaceTexture`, `glutSurfaceTexture`, NSOpenGLContext's
  `createTexture:fromView:internalFormat:`; `surface_texture.m`): a swap of the drawn context keeps a
  copy of its frame on the GPU, and the texture takes the newest one when it is next used. Contexts
  that take part do not use the GL worker. `src/bridge/surface_texture.c` does the same on Apple's GL,
  which crashes when two threads use one context. So it keeps a list of the context that is current on
  each thread, and a surface that another thread is drawing gives its first picture at its next swap.
- Core Image and Quartz Composer still draw into the host's GL, so what they draw into a program's
  GL context is not seen.
- Pbuffers, those of CGL, AGL and `NSOpenGLPixelBuffer`, are not the host's, which no longer makes
  any (`gl_more.c`). A context draws into a pbuffer as into a window of its size; the pixels go
  through main memory when it leaves for another face, level or drawable, when it or another context
  comes back to draw on, and when they become a texture. Only the picture is kept: for a color pbuffer
  not its depths, and for one that two contexts draw into, what the one attached last draws.

A GL function that mgl has under its core, `EXT`, `ARB`, `APPLE` or `ATI` name answers to the
others too. A function it does not have logs its name once and does nothing. All of OpenGL 2.1 and
the extensions of Apple's legacy profile are there. Of the core profile these are missing: 3.2's
`glGetMultisamplefv` and `glTexImage3DMultisample`; 3.3's timer queries (`glQueryCounter`), second
colour outputs and packed attributes (`glVertexAttribP*`); and most of 4.0 and 4.1: uniforms and
attributes of doubles, subroutines, indirect draws, transform feedback objects, tessellation,
viewport arrays and program binaries.

Known differences from Apple's GL:

- A generic vertex attribute and the conventional one with its number (3 and the colour) are one
  and the same, as on NVIDIA's cards; Apple keeps them apart.
- A `flat` input takes the value of a primitive's first vertex; GL takes the last one's unless told
  otherwise. `glShadeModel(GL_FLAT)` does take the last one's.
- The pattern of `glLineStipple` starts again at each segment of a strip when a vertex program or
  shader draws it.
- An attribute that a shader reads only behind `if (false)` counts as read.
- A buffer that is deleted while a vertex array object that is not bound uses it is gone at once;
  Apple keeps it for that object.
- `glMap1*` and `glMap2*` are not kept in display lists, and `glDepthBoundsEXT` does not limit drawing.
- `glClipPlane` holds for `gl_ClipVertex`, or for `gl_Position` in a shader that does not write that, as OpenGL's
  specification has it; Apple's GL ignores the planes in the second case. Valve's games count on it with an ATI card, the
  kind we report: without it a portal shows what stands behind the wall of the other one. A program gets a second vertex
  function for this (`clip.m`), made when it is first drawn with a plane on.
- `GL_CLAMP` never blends with the border, as on ATI's cards, and a border has one of Metal's three
  colours: clear, black or white.
- `GL_TEXTURE_LOD_BIAS` needs macOS 26.
- Logic operations need an Apple GPU and a colour buffer of normalized integers.
- `CGLCopyContext` does not copy texture bindings between contexts that share nothing.
- A blit that resolves a multisampled buffer into one of another colour format is drawn; Apple's GL refuses it.
- One-dimensional, three-dimensional and cube textures that lack levels their filter asks for are drawn with
  the levels they have, and cube textures are always filtered across their edges.
- `GL_RGB5_A1` and `GL_RGBA4` are kept with 8 bits a channel.

A context that enables `kCGLCEMPEngine` runs its GL calls on a worker thread,
as Apple's multithreaded engine did. The worker gets them in pieces of 128 KB, so
that it sleeps most of the time and leaves the fast cores to the game. It also
presents, with the game at most one frame ahead of it. A buffer that is emptied
and mapped gets new memory on the game's thread, so refilling it waits for nobody.
The same holds for `glMapBufferRange` with an invalidating or unsynchronized
mapping, and any number of buffers can be mapped at once.
Fences are numbered on the game's thread, so setting, testing and deleting one waits for
nobody either; waiting for one waits until the worker and then the GPU have reached it.
Names for new buffers and textures are found on the game's thread as well, and buffers are
deleted by the worker when it comes to that call. Until then a program that uses the name again waits.
`glTexSubImage2D` from the program's memory takes up to 256 KB of pixels along in the queue.
Another context of its group waits for those updates before every call that uses a texture's
picture (`USES` in `tools/gen_mgl_bridges.py`), whether it binds the texture again or not.
Without that engine, a context that changes a texture or buffer hands its commands over at once
(`mgl_hand_over`) if its group has another context and it isn't the one that presents: Call of
Duty 4 loads its pictures in a second context on a thread that never calls `glFlush`.
A call waits for the worker only if it returns something, or takes more data or data of
unknown size. A game that waits too often for the worker to be worth it (more than a few
times a frame, for example while it loads) gets its calls run directly for 32 frames,
then for twice as long each time, up to 4,096. `S32_MGL_WAITS=5` prints every five
seconds which calls waited and how often. `S32_MGL_THREADED=0` keeps everything on
the game's thread, `=1` gives every context a worker that only encodes Metal
commands, and `=2` runs every context's GL calls on a worker. `S32_MGL_SHADER_CACHE`
moves (or with `0` turns off) the translation cache in
`~/Library/Caches/32Silicon/mgl-shaders`; the cache ignores comments and drops
what no game used for two weeks. `S32_MGL_FRAMES_AHEAD` (default 2)
is how many presented frames may still be on the GPU when a present returns.
Without V-Sync the game draws as fast as it can, and a separate queue copies its frames
to the screen as fast as macOS takes them, without waiting for the display. A game that
covers the screen gets every frame taken, in order; in a window macOS may take fewer, and
then the newest finished frame goes first. `S32_MGL_EVERY_FRAME=0` hands over one frame per
refresh, as 0.1.6 to 0.2.1 did. In the
game's own queue that copy waited behind the frames drawn since, and a busy GPU
missed up to a third of the refreshes (Deus Ex: 82 to 112 of 144 a second shown).
When the newest finished frame is on the screen already, the copy waits for the next one
that the GPU will finish. It must not wait for the newest: that one is up to two frames
behind, so a game that the GPU limits lost every frame in between (68 a second drawn, 23
shown; now 64 and 64).
`S32_MGL_FILL_NEW=1` fills every new render target with magenta, to find pictures that
read one before it is written.
`S32_MGL_GPU_TIME` and
`S32_MGL_GPU_PASSES=seconds` log GPU time; `S32_MGL_PASS_DUMP` and
`S32_MGL_DUMP_FRAME` (with `S32_MGL_DUMP_EVERY` and `S32_MGL_DUMP_COUNT` for
more frames) write every render target, a line per draw and the ARB programs
used; `S32_MGL_FAIL_DUMP` keeps GLSL and ARB programs that do not compile and MSL that Metal rejects.

To compare with Apple's GL, which works with either backend: `S32_TRACE_FRAME`
picks a frame, `S32_DUMP_TEX=names` with `S32_DUMP_TEX_DIR` saves those
textures as RGBA floats, level by level and face by face, when it ends, `S32_DRAW_ONLY_FP=names` (or `-names`) draws only
with (or without) those ARB fragment programs during it, and
`S32_TRACE_PARAMS` adds program parameter values to `S32_TRACE_CALLS`.

## Shaders

GLSL goes through glslang (GLSL to SPIR-V) and SPIRV-Cross (SPIR-V to MSL),
fetched at pinned tags into `vendor/` by `tools/fetch_shader_tools.py` and
built into a static library. Loose uniforms are gathered into one uniform
block per stage (glslang's relaxed Vulkan rules), so `glUniform*` writes a
CPU copy that is bound with `setVertexBytes`/`setFragmentBytes` or a ring
buffer at draw time. Names in older shaders that later versions or Vulkan's rules made
words of the language (`texture`, `sample`, `sampler`, ...) get the ending `_mgl` for the
compiler; the program asks for and is told the names it wrote. So do names that mean something in
Metal's language (`new`, `float4`, a local `dfdx`), and every function and structure without a capital:
they would stand beside Metal's library, where a game's `rsqrt` or `log10` is ambiguous. The texture functions of
`GL_EXT_gpu_shader4` and `GL_EXT_texture_array` become those of GLSL 1.50, or small functions put in front of the shader
where that has none. ARB programs (`arb_program.cpp`) and the fixed function (`ffpgen.m`) are written as GLSL and take
the same way.

Metal needs 10 to 50 ms for a shader it has never seen, and games link hundreds of
programs before their first picture. `builds.m` hands every stage to a few threads at
the moment the program is linked, and the first draw that needs one waits for it, or
compiles it itself if no thread has begun. The first picture of Surgeon Simulator's
first start comes after 13 instead of 46 seconds; later starts find everything in
macOS's own cache. A program that Metal refuses therefore counts as linked until its
first draw. The log names every shader that is refused (the first 20, then how many),
with the compiler's first complaint and the line it is about, and every step that takes
longer than 5 seconds (`work.m`, `S32_SLOW_SHADERS`). When the program ends, the log counts the
draws that were left out, the formats of the textures, of those copied from the picture and of those
drawn into, and OpenGL's errors with the call that made them. New memory of Apple's GPUs looks pink, so when
a good part of a picture is pink, the log says once which of the textures it was drawn with hold that
colour and how they came by it (`pink.m`). `S32_MGL_BUILDERS` sets the number
of threads (default: two fewer than the Mac has cores, `0`: compile while linking).

That gains nothing in a game that makes a program and draws with it at once, hundreds of
times while it loads: every one of those draws waited for its own shaders. So the
builders make the pipeline too, and the draw is recorded with a pipeline that isn't there
yet (`ahead.m`). The thread that plays the record back (`encode.m`, the one of
`S32_MGL_THREADED=1`) waits for it when it comes to that draw, while the game goes on and
hands over the next program. Every draw is made, in the program's order. If Metal refuses
the form of a shader that a pipeline needs, the plain one is taken; a draw whose
pipeline Metal refuses is left out, as before. Recording costs some time, so a context
begins with it when it needs a new pipeline, in the middle of a frame if need be, and stops
after 120 frames without one, or 960 command buffers if it presents nothing. Contexts that share objects see each other's work by
the order in Metal's queue; so before one hands over commands, it waits until the others'
records have been played as far as they go. On an M1 the first load of a street in Deus Ex:
Human Revolution takes 55 instead of 185 seconds, and its longest stop 1.7 instead of 8.
`S32_MGL_PIPELINES_AHEAD=0` turns this off, `=2` lets every context record from the start
(for tests). It is off with `S32_MGL_THREADED=0`, `S32_MGL_BUILDERS=0` and `S32_MGL_PASS_DUMP`.

Vertex outputs and fragment inputs meet by name: the Metal attribute of a
varying is made of its name and size, never of a number given out while the
process runs. Stages of different programs, and those that the cache keeps from
an earlier launch, would not fit each other otherwise. The tests start with an
empty cache; to run them with a full one, run them twice with
`S32_MGL_SHADER_CACHE` set to one folder.

A legacy program that has only one stage gets the fixed function's other stage
(`mgl_ffp_partner`), made for the current state and for the varyings the
program uses.

## What Metal does not have

Metal has no wide or dashed lines, no smooth points, no polygons drawn as
points, no logic operations, no alpha test, no colours for back faces and no
stippled polygons. They cost nothing while they are off: a change of state sets
bits in `ctx->detour` (`variants.m`), and a draw tests that word once.

- `mgl_fragment_text` (`capture.m`) adds what is asked for to a program's own
  fragment function: stipple, logic operation (it reads the framebuffer),
  smooth points, sprite coordinates, two sides, flat colours. Each combination
  is compiled once per program and is part of the pipeline's key.
- `lines.m` draws lines that are wide, dashed or smooth, and polygons as
  outlines or corners. The program's vertex function runs once per corner of
  the quads and reads its attributes from the buffers itself.
- Vertex arrays may lie at any address and stride in a buffer; what the address
  is less aligned than the stride goes into the pipeline's vertex descriptor.
  Arrays of doubles, and of 32-bit integers a shader reads as floats, are turned
  into floats for each draw.
- The arrays of the fixed pipeline (`glVertexPointer`, `glNormalPointer`, …) and
  those of `glVertexAttribPointer` are separate, with a switch and a pointer each.
  A shader gets the kind it names; only for positions does the other kind step in
  when the named one is off, as with Apple's OpenGL (`mgl_vao_choose`; the tests
  `gl_position_arrays` and `gl_attribute_arrays` hold what Apple's draws).
- An array may stay on although its buffer is deleted or its pointer leads nowhere. A draw looks
  only at the arrays its vertex stage reads (`mgl_arrays_read`), and at edge flags only for the
  outlines of polygons. An attribute that a shader declares and never reads has no place, as with
  Apple's OpenGL (tests `gl_dead_arrays` and `gl_feedback_arrays`).
- Metal leaves the contents of a new texture undefined, and macOS fills them with magenta.
  With Apple's OpenGL a texture defined without data is black and transparent, or opaque
  where its format has no alpha. `clear_empty` (`objects.m`) clears the colour levels that
  nothing has filled before their first use (test `gl_unfilled_textures`).
  A texture whose first level was never defined, or a cube map that misses a face, reads as
  black in a program, and the fixed functions leave it out (test `gl_missing_levels`).
  A texture that only misses smaller levels is still drawn, where Apple's OpenGL gives black.
- Depths to compare with are kept between 0 and 1 as GL does for 16 and 24 bits;
  textures of 32 bits get a variant that leaves them alone. Another variant
  applies `GL_DEPTH_TEXTURE_MODE` to `shadow2D`.

Orientation: mgl keeps GL's memory layout (row 0 is the bottom row), so
textures uploaded by the guest and textures rendered by it read the same way
they do in GL. Vertex shaders negate `gl_Position.y` and map depth from
[-1, 1] to [0, 1]; with that, viewport, scissor and `gl_FragCoord` values are
the same numbers in GL and Metal, and only the front-face winding is swapped.
The default framebuffer is flipped once, when it is presented.
A window has the samples its pixel format asks for, and each pass ends with their
resolve. The front buffer of a double-buffered window and the auxiliary buffers are
made when a program first draws into or reads one. The front buffer starts with the
picture on the screen, which without V-Sync is still at hand. With V-Sync, and where
there is no window, it starts with what the back buffer holds: the same picture, unless
the program has begun the next one. A program that draws into the
front buffer sees that on the screen after `glFlush`; one that has not touched it for 120
pictures no longer pays for the copy.
A program that draws more pixels than its window has points and shrinks the
result with a last `glBlitFramebuffer` gets the large picture shown on a Retina
display.

## Render passes

A render pass begins lazily, at the first draw after the draw framebuffer or
its attachments change, so a clear issued before any draw becomes the pass's
load action instead of a draw. A clear in the middle of a pass is drawn as a
full-screen quad that writes only the cleared buffers, so the pass is not
split. A whole-buffer depth or stencil clear waits until a draw tests depth or
stencil; one still waiting when the pass ends is not stored but carried to
the buffer's next use, and a clear to the value the buffer is known to hold
is skipped. A full-size `glBlitFramebuffer` resolve right after a multisample
pass becomes that pass's store-and-resolve, unless the pass read the picture it
resolves into: tiles finish one by one, so the others would read the new one.

A texture's mip chain built the D3D9 way (blit level L into a scratch
renderbuffer at half size, copy it back as level L+1) is recognised once and
then done with blit-encoder mipmap generation plus a copy into the scratch
buffer, all in one blit encoder. `glReadPixels` of a texture of at most 16
texels, which is kept in shared memory, reads it directly once the work that
last wrote it is finished, instead of waiting for everything queued.

## Memory

On Apple silicon a shared MTLBuffer is CPU-visible. Buffer storage is
allocated in guest-addressable memory and wrapped with
`newBufferWithBytesNoCopy`, so `glMapBuffer*` returns a guest pointer into
the GPU's own buffer and needs no copy. Writes to a buffer the GPU may still
be reading (`glBufferData`, `glBufferSubData`, a mapping without
`GL_MAP_UNSYNCHRONIZED_BIT`) give the buffer new storage instead of waiting,
as GL's orphaning does.

## Order of work

1. Core profile, enough for BioShock Infinite: contexts, buffers, textures
   and samplers, framebuffers, programs, vertex arrays, draws, clears, blits,
   queries and syncs, headless presentation. Tested with the GL guest tests
   run under `S32_MGL=1` and with frame dumps compared against Apple's GL.
2. On-screen presentation, resizing, full screen.
3. Pass planning (load/store actions, clears, blits) and measurements.
4. What Portal, Portal 2, Grid 2, DiRT 3 and Surgeon Simulator need: the
   legacy profile, ARB programs, fixed function, client arrays.
5. Automatic selection.
