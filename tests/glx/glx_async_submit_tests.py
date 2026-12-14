"""Exercise the x64 GLX IQM submission modes with a simulated OpenGL driver."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[2] / "code" / "rendererglx" / "glx_iqm_cache.inc"


def function(text, signature):
    start = text.index(signature)
    return text[start:text.index("\n}", start) + 2] + "\n"


class AsyncSubmitTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        iqm = SOURCE.read_text(encoding="utf-8")
        stream = SOURCE.with_name("glx_stream.cpp").read_text(encoding="utf-8")
        common = SOURCE.resolve().parents[1] / "renderercommon"
        helpers = function(stream, "static void GLX_Stream_ClearGLErrors(")
        helpers += function(stream, "static GLenum GLX_Stream_GetGLError(")
        helpers += iqm[iqm.index("struct IQMSlot"):iqm.index("void GLX_Stream_PrintIQMStats(")]
        helpers += function(iqm, "qboolean GLX_Stream_IQMRanges(")
        helpers += function(stream, "static qboolean GLX_Stream_StrategyNeedsFrameFence(")
        helpers += function(stream, "void GLX_Stream_FrameComplete(")
        compiler = shutil.which("cl" if os.name == "nt" else "c++")
        if not compiler:
            raise unittest.SkipTest("C++ compiler required for GLX asynchronous submission fixture")
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        src = Path(temp.name) / "async_submit.cpp"
        cls.exe = src.with_suffix(".exe")
        src.write_text(STUBS + helpers + CHECKS, encoding="utf-8")
        args = ([compiler, "/nologo", "/W4", "/std:c++17", "/I" + str(common),
                 "/Fe:" + str(cls.exe), str(src)] if os.name == "nt" else
                [compiler, "-std=c++17", "-I", str(common), str(src), "-o", str(cls.exe)])
        cls.flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
        subprocess.run(args, cwd=temp.name, creationflags=cls.flags, check=True)

    def check_case(self, case):
        result = subprocess.run([str(self.exe), case], cwd=self.exe.parent, capture_output=True,
                                text=True, creationflags=self.flags)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_eligibility(self):
        self.check_case("eligibility")

    def test_only_iqm_draws_enable_async_submission(self):
        self.check_case("auxiliary")

    def test_frame_fences(self):
        self.check_case("fences")

    def test_pending_fence_on_mode_change(self):
        self.check_case("transition")

    def test_sync_failures(self):
        self.check_case("failure")

    def test_deferred_errors_on_exit(self):
        self.check_case("errors")

    def test_deferred_error_limit(self):
        self.check_case("limit")


STUBS = r"""
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <new>
#if !defined(_M_X64) && !defined(__x86_64__)
#error This fixture requires an x64 compiler
#endif
#define TR_VERTEX_CACHE_BYTES 4096u
#define TR_VERTEX_CACHE_MIN 4u
#include "tr_vertex_cache.h"
#include "tr_glx_iqm_limits.h"
using GLuint = unsigned;
using GLenum = unsigned;
using qboolean = int;
enum { qfalse, qtrue, GL_ARRAY_BUFFER, GL_DYNAMIC_STORAGE_BIT, GL_SYNC_GPU_COMMANDS_COMPLETE,
       GL_ALREADY_SIGNALED, GL_CONDITION_SATISFIED, GL_TIMEOUT_EXPIRED, GL_WAIT_FAILED,
       GL_NO_ERROR=0, SHADER_MAX_INDEXES=12000 };
struct cvar_t { int integer; };
enum class StreamStrategy { PersistentMapped, OrphanSubData };
struct StreamState {
    bool persistentMapped = true, syncReady = true, drawEnabled = false, frameTouched = false;
    cvar_t *r_glxStreamTess = nullptr;
    StreamStrategy strategy = StreamStrategy::PersistentMapped;
    void *frameSync = nullptr;
    unsigned syncFenceSkips = 0, syncInsertions = 0, syncFailures = 0, frames = 0, writeOffset = 0;
};
struct glxIQMRanges_t {
    const void *attr[3];
    unsigned bytes[3];
    const unsigned *indexes;
    int count;
    unsigned buffer, offset[4];
    int auxiliary;
    unsigned uploadedBytes;
};
qboolean GLX_Stream_IQMRanges(StreamState *, glxIQMRanges_t *);
static bool GLX_Stream_DrawEnabled(const StreamState &state) { return state.drawEnabled; }
static void GLX_Stream_InvalidateArrayBufferCache(StreamState *) {}
static GLuint GLX_Stream_BindPreserving(StreamState *, GLuint) { return 0; }
static void GLX_Stream_RestoreBinding(StreamState *, GLuint) {}

enum { PRINT_WARNING = 1 };
static unsigned queries, pending, warnings;
static bool invalidWarning;
static GLenum getError() {
    ++queries;
    if (!pending) return GL_NO_ERROR;
    --pending;
    return 0x500u + queries - 1;
}
struct Imports {
    void Printf(int level, const char *, unsigned error) {
        if (level != PRINT_WARNING || error != 0x500u + warnings) invalidWarning = true;
        ++warnings;
    }
};
static Imports &RI() { static Imports imports; return imports; }

static unsigned tokens[16], fences, polls, deletes, uploads, buffers;
static GLenum waitResult = GL_ALREADY_SIGNALED;
static void *polled, *released;
static bool invalidSync, failFence;
static void *insertFence(GLenum kind, unsigned flags) {
    if (kind != GL_SYNC_GPU_COMMANDS_COMPLETE || flags || fences >= 16) invalidSync = true;
    return failFence || invalidSync ? nullptr : &tokens[fences++];
}
static GLenum pollFence(void *f, unsigned flags, uint64_t timeout) {
    if (!f || flags || timeout) invalidSync = true;
    polled = f;
    ++polls;
    return waitResult;
}
static void releaseFence(void *f) { released = f; ++deletes; }
static void allocate(int, GLuint *name) { *name = ++buffers; }
static void destroy(int, GLuint *) {}
static void storage(GLenum, unsigned, const void *, unsigned) {}
static void update(GLenum, unsigned, unsigned, const void *) { ++uploads; }
static struct {
    decltype(&getError) GetError = getError;
    decltype(&insertFence) FenceSync = insertFence;
    decltype(&pollFence) ClientWaitSync = pollFence;
    decltype(&releaseFence) DeleteSync = releaseFence;
    decltype(&allocate) GenBuffers = allocate;
    decltype(&destroy) DeleteBuffers = destroy;
    decltype(&storage) BufferStorage = storage;
    decltype(&update) BufferSubData = update;
} s_fns;
"""

CHECKS = r"""
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (0)
#define BEGIN() GLX_Stream_BeginAsyncFrame(&state, qtrue)
#define DRAW() GLX_Stream_IQMRanges(&state, &draw)
#define END() GLX_Stream_FrameComplete(&state)
#define REJECT(field,bad,good) do { \
    CHECK(BEGIN() && iqm.current.submitMode == 2); field = (bad); \
    CHECK(!BEGIN() && !iqm.current.submitMode); field = (good); \
} while (0)

int main(int argc, char **argv) {
    CHECK(argc == 2);
    StreamState state;
    cvar_t mode{2}, cache{1}, upload{1}, tess{1};
    r_glxAsyncSubmit = &mode;
    r_glxIQMCache = &cache;
    r_glxIQMUpload = &upload;
    const unsigned triangle[] = {0, 1, 2};
    glxIQMRanges_t draw{};
    draw.indexes = triangle;
    draw.count = 3;
    CHECK(!BEGIN() && !iqm.current.submitMode && !queries); // no successful previous frame
    if (!std::strcmp(argv[1], "eligibility")) {
        iqm.last.draws = 1;
        CHECK(BEGIN() && !GLX_Stream_BeginAsyncFrame(&state, qfalse) && !iqm.current.submitMode);
        CHECK(BEGIN() && !GLX_Stream_BeginAsyncFrame(nullptr, qtrue) && !iqm.current.submitMode);
        REJECT(r_glxAsyncSubmit,nullptr,&mode); REJECT(mode.integer,0,2);
        REJECT(iqm.last.draws,0,1); REJECT(iqm.last.fallbacks,1,0); REJECT(iqm.failed,true,false);
        REJECT(state.drawEnabled,true,false); REJECT(state.r_glxStreamTess,&tess,nullptr);
        REJECT(r_glxIQMCache,nullptr,&cache); REJECT(cache.integer,0,1);
        REJECT(state.syncReady,false,true); REJECT(state.persistentMapped,false,true);
        REJECT(s_fns.BufferStorage,nullptr,storage); REJECT(s_fns.BufferSubData,nullptr,update);
        CHECK(!iqm.active && !buffers && !polls && !uploads);
        mode.integer = 1;
        CHECK(BEGIN() && iqm.current.submitMode == 1);
        END();
        CHECK(!fences && !BEGIN());
    } else if (!std::strcmp(argv[1], "auxiliary")) {
        draw.auxiliary = 1;
        CHECK(DRAW() && draw.buffer && uploads && !iqm.current.draws);
        END();
        CHECK(!iqm.last.draws && !BEGIN());
        // A mixed frame counts only the IQM draw, regardless of ordering.
        CHECK(DRAW());
        draw.auxiliary = 0;
        CHECK(DRAW());
        draw.auxiliary = 1;
        CHECK(DRAW() && iqm.current.draws == 1);
        END();
        CHECK(iqm.last.draws == 1 && BEGIN() && iqm.current.submitMode == 2);
        // Auxiliary draws alone cannot keep an active async sequence alive.
        CHECK(DRAW());
        END();
        CHECK(!iqm.last.draws && !BEGIN() && !iqm.current.submitMode);
    } else if (!std::strcmp(argv[1], "fences")) {
        CHECK(DRAW());
        END();
        CHECK(fences == 1 && iqm.slots[0].fence == &tokens[0] && iqm.slot == 1);
        mode.integer = 1;
        CHECK(BEGIN() && DRAW());
        mode.integer = 2;  // completion must use the mode selected at the start
        END();
        CHECK(fences == 2 && iqm.last.submitMode == 1 && iqm.slots[1].fence == &tokens[1]);
        CHECK(BEGIN() && DRAW() && DRAW());
        CHECK(polls == 1 && deletes == 1 && released == &tokens[0]);
        state.frameTouched = true; // a separate mapped stream still requires its own fence
        mode.integer = 0;
        END();
        CHECK(fences == 3 && !iqm.slots[0].fence && state.frameSync == &tokens[2]);
        CHECK(state.syncInsertions == 1 && !state.frameTouched && !state.syncFailures);
        CHECK(iqm.last.submitMode == 2 && iqm.last.draws == 2 && iqm.last.repeated > 0);
        CHECK(!iqm.active && !iqm.blocked && !iqm.current.submitMode && !iqm.current.draws);
        CHECK(!BEGIN() && DRAW());
        END();
        CHECK(fences == 4 && iqm.slots[1].fence == &tokens[3] && !iqm.last.submitMode);
    } else if (!std::strcmp(argv[1], "transition")) {
        CHECK(DRAW());
        END();
        CHECK(BEGIN() && DRAW());
        END();
        CHECK(fences == 1 && !polls && uploads == 2);
        waitResult = GL_TIMEOUT_EXPIRED;
        CHECK(BEGIN() && !DRAW() && !DRAW());
        CHECK(polls == 1 && polled == &tokens[0] && !deletes && uploads == 2);
        CHECK(!iqm.active && iqm.blocked && !iqm.failed && iqm.current.fallbacks == 2);
        END();
        CHECK(iqm.slots[0].fence == &tokens[0] && !iqm.blocked && fences == 1);
        CHECK(!BEGIN() && DRAW()); // recovery frame resumes normal fencing
        END();
        CHECK(fences == 2 && !iqm.last.submitMode);
        waitResult = GL_CONDITION_SATISFIED;
        CHECK(BEGIN() && DRAW());
        CHECK(polls == 2 && polled == &tokens[0] && deletes == 1 && released == polled);
        END();
        CHECK(!iqm.slots[0].fence && fences == 2 && iqm.last.submitMode == 2 && !iqm.failed);
    } else if (!std::strcmp(argv[1], "errors")) {
        // Warm both buffers first. Their one-time upload validation still uses GetError.
        CHECK(DRAW());
        END();
        CHECK(BEGIN() && DRAW());
        END();
        CHECK(iqm.slots[0].validated && iqm.slots[1].validated);
        queries = 0;
        pending = 2;
        for (int nextMode : {2, 1, 2}) {
            mode.integer = nextMode;
            CHECK(BEGIN() && DRAW());
            END();
            CHECK(!queries && !warnings && pending == 2);
        }
        CHECK(!GLX_Stream_BeginAsyncFrame(&state, qfalse));
        CHECK(!iqm.current.submitMode && queries == 3 && !pending && warnings == 2);
        // A second stereo eye must leave fresh errors for the strict check.
        pending = 1;
        CHECK(!GLX_Stream_BeginAsyncFrame(&state, qfalse) && queries == 3 && pending == 1);
        END();
        CHECK(!BEGIN() && queries == 3 && pending == 1 && warnings == 2);
    } else if (!std::strcmp(argv[1], "limit")) {
        iqm.last.draws = 1;
        iqm.last.submitMode = 1;
        mode.integer = 0;
        pending = 10;
        CHECK(!GLX_Stream_BeginAsyncFrame(nullptr, qtrue) && !queries);
        CHECK(!BEGIN() && queries == 8 && warnings == 8 && pending == 2);
        END();
        CHECK(!BEGIN() && queries == 8 && pending == 2);
    } else if (!std::strcmp(argv[1], "failure")) {
        CHECK(DRAW());
        END();
        CHECK(BEGIN() && DRAW());
        END();
        waitResult = GL_WAIT_FAILED;
        CHECK(BEGIN() && !DRAW() && iqm.failed && !deletes);
        END();
        CHECK(!BEGIN() && !DRAW() && uploads == 2);
        GLX_IQMShutdown();
        CHECK(deletes == 1 && !iqm.failed);
        failFence = true;
        CHECK(!BEGIN() && DRAW());
        END();
        CHECK(iqm.failed && !BEGIN() && !DRAW());
    } else {
        return 2;
    }
    CHECK(!invalidSync && !invalidWarning);
    GLX_IQMShutdown();
    return 0;
}
"""


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, add_help=False)
    parser.add_argument("--source", type=Path, default=SOURCE)
    options, remaining = parser.parse_known_args()
    SOURCE = options.source
    unittest.main(argv=[sys.argv[0], *remaining])
