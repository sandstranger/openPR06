#!/usr/bin/env python3
"""Generates opr06_gl_guard.c from glad.h (glad 0.1.36 has no debug wrappers of its own).

Every GL function of the renderer module is a glad pointer (glad_glXxx, glXxx is a macro for it).
OPR06_GLGuard_Install() puts a wrapper in front of each loaded one that checks the calling thread
has the GL context current (r_glRenderThread moves it between the main thread and the render
thread) and otherwise calls OPR06_GLGuard_Foreign(name) first, which takes the context over.

The render pass trace (r_gles3PassTrace, gles3_Backend.cpp): while OPR06_GLTrace_Enable(1) is on, every
GL call that starts, ends or can end a tile pass (framebuffer binds, clears, invalidations, blits, copies,
readbacks, texture and buffer writes, mipmaps, syncs, flushes, queries, compute, attachment changes) reports
itself with two of its arguments (OPR06_GLTrace_Call), and the draws are counted (OPR06_GLTrace_Draw).
Off, it costs a relaxed load a call.

Run after regenerating glad.h:  python gen_gl_guard.py
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
TYPEDEF = re.compile(r'^typedef (.+?) \(APIENTRYP (PFN[A-Z0-9_]+PROC)\)\((.*)\);$')
GLAPI = re.compile(r'^GLAPI (PFN[A-Z0-9_]+PROC) glad_(\w+);$')


def param_names(params):
    if params.strip() in ('', 'void'):
        return []
    names = []
    for p in params.split(','):
        p = re.sub(r'\[[^\]]*\]', '', p).strip()
        m = re.search(r'(\w+)$', p)
        if not m:
            sys.exit('cannot name parameter %r' % p)
        names.append(m.group(1))
    return names


# the calls of a tile pass' life: name -> two C expressions of its arguments reported with it
TRACE = {
    'glBindFramebuffer': ('target', 'framebuffer'),
    'glViewport': ('width', 'height'),
    'glClear': ('mask', '0'),
    'glClearBufferfv': ('buffer', 'drawbuffer'),
    'glClearBufferiv': ('buffer', 'drawbuffer'),
    'glClearBufferuiv': ('buffer', 'drawbuffer'),
    'glClearBufferfi': ('buffer', 'drawbuffer'),
    # (an invalidation: the attachments it drops, 1 colour 2 depth 4 stencil; copies and blits: their area in pixels)
    'glInvalidateFramebuffer': ('target', 'opr06_attach_mask(numAttachments, attachments)'),
    'glInvalidateSubFramebuffer': ('target', 'opr06_attach_mask(numAttachments, attachments)'),
    'glDiscardFramebufferEXT': ('target', 'opr06_attach_mask(numAttachments, attachments)'),
    'glBlitFramebuffer': ('mask', 'opr06_area(dstX1 - dstX0, dstY1 - dstY0)'),
    'glCopyTexSubImage2D': ('target', '(long long)width * height'),
    'glCopyTexImage2D': ('target', '(long long)width * height'),
    'glCopyTexSubImage3D': ('target', '(long long)width * height'),
    'glCopyImageSubData': ('srcName', '(long long)srcWidth * srcHeight * srcDepth'),
    'glCopyImageSubDataEXT': ('srcName', '(long long)srcWidth * srcHeight * srcDepth'),
    'glCopyImageSubDataOES': ('srcName', '(long long)srcWidth * srcHeight * srcDepth'),
    'glReadPixels': ('width', 'height'),
    'glTexImage2D': ('target', 'width'),
    'glTexSubImage2D': ('target', 'width'),
    'glTexImage3D': ('target', 'width'),
    'glTexSubImage3D': ('target', 'width'),
    'glCompressedTexImage2D': ('target', 'width'),
    'glCompressedTexSubImage2D': ('target', 'width'),
    'glCompressedTexImage3D': ('target', 'width'),
    'glCompressedTexSubImage3D': ('target', 'width'),
    'glTexStorage2D': ('target', 'width'),
    'glTexStorage3D': ('target', 'width'),
    'glTexStorage2DMultisample': ('target', 'width'),
    'glGenerateMipmap': ('target', '0'),
    'glBufferData': ('target', 'size'),
    'glBufferSubData': ('target', 'size'),
    'glBufferStorageEXT': ('target', 'size'),
    'glMapBufferRange': ('target', 'length'),
    'glUnmapBuffer': ('target', '0'),
    'glFlushMappedBufferRange': ('target', 'length'),
    'glCopyBufferSubData': ('writeTarget', 'size'),
    'glFenceSync': ('condition', '0'),
    'glClientWaitSync': ('flags', '(long long)timeout'),
    'glWaitSync': ('flags', '0'),
    'glFlush': ('0', '0'),
    'glFinish': ('0', '0'),
    'glBeginQuery': ('target', 'id'),
    'glEndQuery': ('target', '0'),
    'glBeginQueryEXT': ('target', 'id'),
    'glEndQueryEXT': ('target', '0'),
    'glQueryCounterEXT': ('target', 'id'),
    'glDispatchCompute': ('num_groups_x', 'num_groups_y'),
    'glDispatchComputeIndirect': ('0', '0'),
    'glMemoryBarrier': ('barriers', '0'),
    'glFramebufferTexture2D': ('attachment', 'texture'),
    'glFramebufferTextureLayer': ('attachment', 'texture'),
    'glFramebufferRenderbuffer': ('attachment', 'renderbuffer'),
    'glFramebufferTexture2DMultisampleEXT': ('attachment', 'texture'),
    'glDrawBuffers': ('n', 'n > 0 ? bufs[0] : 0'),
    'glReadBuffer': ('src', '0'),
    'glBeginTransformFeedback': ('primitiveMode', '0'),
    'glEndTransformFeedback': ('0', '0'),
    'glFramebufferFetchBarrierEXT': ('0', '0'),
    'glBlendBarrier': ('0', '0'),
    'glBlendBarrierKHR': ('0', '0'),
}


def traced_draw(name):
    return (name.startswith('glDraw') or name.startswith('glMultiDraw')) and not name.startswith('glDrawBuffers')


def main():
    typedefs = {}
    funcs = []
    for line in open(os.path.join(HERE, 'glad.h'), encoding='utf-8'):
        line = line.rstrip('\r\n')
        m = TYPEDEF.match(line)
        if m:
            typedefs[m.group(2)] = (m.group(1).strip(), m.group(3).strip())
            continue
        m = GLAPI.match(line)
        if m:
            funcs.append((m.group(2), m.group(1)))
    out = []
    w = out.append
    w('/* Generated by gen_gl_guard.py from glad.h: do not edit. */')
    w('#include "glad.h"')
    w('#include "opr06_gl_guard.h"')
    w('#include <pthread.h>')
    w('')
    w('/* the thread the context is current on, as the renderer last recorded it */')
    w('static pthread_t opr06_guardOwner;')
    w('static int opr06_guardOwnerSet;')
    w('')
    w('void OPR06_GLGuard_SetOwner(int callerOwns) {')
    w('    if (callerOwns) {')
    w('        opr06_guardOwner = pthread_self();')
    w('        __atomic_store_n(&opr06_guardOwnerSet, 1, __ATOMIC_RELEASE);')
    w('    } else {')
    w('        __atomic_store_n(&opr06_guardOwnerSet, 0, __ATOMIC_RELEASE);')
    w('    }')
    w('}')
    w('')
    w('/* r_gles3PassTrace: on while the renderer traces a frame\'s passes */')
    w('static int opr06_traceOn;')
    w('void OPR06_GLTrace_Enable(int on) { __atomic_store_n(&opr06_traceOn, on, __ATOMIC_RELEASE); }')
    w('#define OPR06_TRACE(name, a, b) do { if (__atomic_load_n(&opr06_traceOn, __ATOMIC_RELAXED)) OPR06_GLTrace_Call(name, (long long)(a), (long long)(b)); } while (0)')
    w('#define OPR06_TRACE_DRAW() do { if (__atomic_load_n(&opr06_traceOn, __ATOMIC_RELAXED)) OPR06_GLTrace_Draw(); } while (0)')
    w('')
    w('/* the trace\'s arguments: the attachments an invalidation drops (1 colour, 2 depth, 4 stencil), an area */')
    w('static inline long long opr06_attach_mask(GLsizei n, const GLenum *a) {')
    w('    long long m = 0;')
    w('    for (GLsizei i = 0; i < n; i++) {')
    w('        switch (a[i]) {')
    w('        case GL_DEPTH: case GL_DEPTH_ATTACHMENT: m |= 2; break;')
    w('        case GL_STENCIL: case GL_STENCIL_ATTACHMENT: m |= 4; break;')
    w('        case GL_DEPTH_STENCIL_ATTACHMENT: m |= 6; break;')
    w('        default: m |= 1; break; /* GL_COLOR, GL_COLOR_ATTACHMENTi */')
    w('        }')
    w('    }')
    w('    return m;')
    w('}')
    w('static inline long long opr06_area(GLint w, GLint h) { const long long a = (long long)w * h; return a < 0 ? -a : a; }')
    w('')
    w('static inline void opr06_guard(const char *name) {')
    w('    if (!__atomic_load_n(&opr06_guardOwnerSet, __ATOMIC_ACQUIRE) || !pthread_equal(pthread_self(), opr06_guardOwner)) {')
    w('        OPR06_GLGuard_Foreign(name);')
    w('    }')
    w('}')
    w('')
    for name, pfn in funcs:
        if pfn not in typedefs:
            sys.exit('no typedef for %s (%s)' % (name, pfn))
        ret, params = typedefs[pfn]
        args = ', '.join(param_names(params))
        call = 'opr06_real_%s(%s)' % (name, args)
        w('static %s opr06_real_%s;' % (pfn, name))
        trace = ''
        if name in TRACE:
            trace = 'OPR06_TRACE("%s", %s, %s); ' % (name, TRACE[name][0], TRACE[name][1])
        elif traced_draw(name):
            trace = 'OPR06_TRACE_DRAW(); '
        w('static %s APIENTRY opr06_guard_%s(%s) { opr06_guard("%s"); %s%s%s; }' % (
            ret, name, params if params else 'void', name, trace, '' if ret == 'void' else 'return ', call))
    w('')
    w('int OPR06_GLGuard_Installed(void) {')
    w('    return glad_glGetError != NULL && glad_glGetError == opr06_guard_glGetError;')
    w('}')
    w('')
    w('void OPR06_GLGuard_Install(void) {')
    for name, pfn in funcs:
        w('    if (glad_%s && glad_%s != opr06_guard_%s) { opr06_real_%s = glad_%s; glad_%s = opr06_guard_%s; }' % (
            name, name, name, name, name, name, name))
    w('}')
    w('')
    open(os.path.join(HERE, 'opr06_gl_guard.c'), 'w', newline='\n').write('\n'.join(out))
    print('%d functions' % len(funcs))


if __name__ == '__main__':
    main()
