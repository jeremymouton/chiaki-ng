// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package com.metallic.chiaki.stream

import android.content.res.AssetManager
import android.graphics.SurfaceTexture
import android.hardware.DataSpace
import android.opengl.EGL14
import android.opengl.EGLConfig
import android.opengl.EGLContext
import android.opengl.EGLDisplay
import android.opengl.EGLExt
import android.opengl.EGLSurface
import android.opengl.GLES11Ext
import android.opengl.GLES30
import android.opengl.Matrix
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.os.SystemClock
import android.util.Log
import android.view.Surface
import java.util.concurrent.CountDownLatch

private const val TAG = "FsrRenderer"

// vUvBH and vUvDF are the pixels above and below, and left and right, of vUv on the screen.
private const val VERTEX_SHADER = """#version 300 es
uniform mat4 uTexMatrix;
uniform vec2 uPixel;
out highp vec2 vUv;
out highp vec4 vUvBH;
out highp vec4 vUvDF;
void main()
{
	vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2);
	vUv = (uTexMatrix * vec4(p, 0.0, 1.0)).xy;
	vec2 dx = (uTexMatrix * vec4(uPixel.x, 0.0, 0.0, 0.0)).xy;
	vec2 dy = (uTexMatrix * vec4(0.0, uPixel.y, 0.0, 0.0)).xy;
	vUvBH = vec4(vUv - dy, vUv + dy);
	vUvDF = vec4(vUv - dx, vUv + dx);
	gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
"""

// Scales the decoder's frame to the screen and stores luma in alpha for RCAS.
private const val COPY_SHADER = """#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision mediump float;
uniform samplerExternalOES uSource;
in highp vec2 vUv;
out vec4 outColor;
void main()
{
	vec3 c = texture(uSource, vUv).rgb;
	outColor = vec4(c, dot(c, vec3(0.25, 0.5, 0.25)));
}
"""

// The Chromecast's decoder labels its frames with these dataspaces from before Android 7's
// standard, transfer and range fields. All three are video range.
private const val LEGACY_BT601_625 = 0x102
private const val LEGACY_BT601_525 = 0x103
private const val LEGACY_BT709 = 0x104

/**
 * Draws decoded frames into [output] sharpened by AMD FSR 1.0's RCAS pass. The decoder
 * renders into [input]. Where the GPU hands out the decoder's Y'CbCr samples as they are, RCAS
 * reads them in one pass (13 ms per 1080p frame on the Chromecast's Mali-G31). Otherwise each
 * frame is copied once out of the decoder's external texture at screen size, then RCAS draws
 * the copy into the window (19 ms). All GL work runs on one thread.
 *
 * FSR's upscaler (EASU) is left out: on the Chromecast's Mali-G31 it took 151 ms per 1080p frame.
 */
class FsrRenderer(
	assets: AssetManager,
	output: Surface,
	width: Int,
	height: Int,
	private val sharpnessPercent: Int)
{
	private val thread = HandlerThread(TAG).apply { start() }
	private val handler = Handler(thread.looper)

	private var outputWidth = 0
	private var outputHeight = 0
	private val sharpness = sharpnessPercent / 100f

	private lateinit var display: EGLDisplay
	private lateinit var context: EGLContext
	private lateinit var window: EGLSurface
	private lateinit var surfaceTexture: SurfaceTexture
	lateinit var input: Surface
		private set

	private var externalTexture = 0
	// Sampling the external texture converts YUV on every fetch, about 6 ms per 1080p frame on
	// the Mali-G31, so RCAS's five taps read this copy instead.
	private var copyTexture = 0
	private var copyFramebuffer = 0
	private var copyProgram = 0
	private var rcasProgram = 0
	private lateinit var yuvRcasSource: String
	// One-pass programs by the GL_EXT_YUV_target name of the Y'CbCr encoding they convert; 0 for
	// one that did not build.
	private val yuvRcasPrograms = HashMap<String, Int>()
	private var yuvTarget = false
	private val texMatrix = FloatArray(16)
	private val identity = FloatArray(16).also { Matrix.setIdentityM(it, 0) }

	// Frame callbacks already queued on the thread can run after teardown.
	private var released = false
	private var drawn = 0
	private var gpuNanos = -1L
	private var statsStart = SystemClock.elapsedRealtime()

	init
	{
		val ready = CountDownLatch(1)
		var failure: Throwable? = null
		handler.post {
			try
			{
				setUp(assets, output)
				resizeCopy(width, height)
			}
			catch(e: Throwable) { failure = e }
			ready.countDown()
		}
		ready.await()
		failure?.let {
			release()
			throw it
		}
	}

	/** The window follows its surface's size; only the copy changes. */
	fun resize(width: Int, height: Int)
	{
		handler.post { resizeCopy(width, height) }
	}

	/** Blocks until the GL thread has let go of the output surface. */
	fun release()
	{
		val done = CountDownLatch(1)
		handler.post {
			tearDown()
			done.countDown()
		}
		done.await()
		thread.quitSafely()
	}

	private fun setUp(assets: AssetManager, output: Surface)
	{
		display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY)
		val version = IntArray(2)
		check(EGL14.eglInitialize(display, version, 0, version, 1)) { "eglInitialize failed" }
		val configs = arrayOfNulls<EGLConfig>(32)
		val count = IntArray(1)
		EGL14.eglChooseConfig(display, intArrayOf(
			EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8,
			EGL14.EGL_RENDERABLE_TYPE, EGLExt.EGL_OPENGL_ES3_BIT_KHR,
			EGL14.EGL_SURFACE_TYPE, EGL14.EGL_WINDOW_BIT,
			EGL14.EGL_NONE), 0, configs, 0, configs.size, count, 0)
		// EGL lists deeper configs first. The Chromecast's display controller can't show a 10-bit
		// buffer itself, so SurfaceFlinger would composite every frame on the GPU the pass needs.
		val config = configs.take(count[0]).firstOrNull { it != null &&
			intArrayOf(EGL14.EGL_RED_SIZE, EGL14.EGL_GREEN_SIZE, EGL14.EGL_BLUE_SIZE).all { size -> attribute(it, size) == 8 } }
			?: error("No 8-bit OpenGL ES 3 config")
		context = EGL14.eglCreateContext(display, config, EGL14.EGL_NO_CONTEXT,
			intArrayOf(EGL14.EGL_CONTEXT_CLIENT_VERSION, 3, EGL14.EGL_NONE), 0)
		check(context != EGL14.EGL_NO_CONTEXT) { "eglCreateContext failed: ${EGL14.eglGetError()}" }
		window = EGL14.eglCreateWindowSurface(display, config, output, intArrayOf(EGL14.EGL_NONE), 0)
		check(window != EGL14.EGL_NO_SURFACE) { "eglCreateWindowSurface failed: ${EGL14.eglGetError()}" }
		check(EGL14.eglMakeCurrent(display, window, window, context)) { "eglMakeCurrent failed" }
		// Present the newest frame at each refresh instead of queueing behind older ones.
		EGL14.eglSwapInterval(display, 0)

		copyProgram = program(VERTEX_SHADER, COPY_SHADER)
		rcasProgram = program(VERTEX_SHADER, assets.open("fsr/rcas.frag").bufferedReader().readText())
		yuvRcasSource = assets.open("fsr/rcas_yuv.frag").bufferedReader().readText()
		yuvTarget = GLES30.glGetString(GLES30.GL_EXTENSIONS).split(' ').contains("GL_EXT_YUV_target")

		val ids = IntArray(1)
		GLES30.glGenTextures(1, ids, 0)
		externalTexture = ids[0]
		GLES30.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, externalTexture)
		GLES30.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES30.GL_TEXTURE_MIN_FILTER, GLES30.GL_LINEAR)
		GLES30.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES30.GL_TEXTURE_MAG_FILTER, GLES30.GL_LINEAR)
		GLES30.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES30.GL_TEXTURE_WRAP_S, GLES30.GL_CLAMP_TO_EDGE)
		GLES30.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES30.GL_TEXTURE_WRAP_T, GLES30.GL_CLAMP_TO_EDGE)
		GLES30.glGenFramebuffers(1, ids, 0)
		copyFramebuffer = ids[0]

		surfaceTexture = SurfaceTexture(externalTexture)
		surfaceTexture.setOnFrameAvailableListener({ draw() }, handler)
		input = Surface(surfaceTexture)
	}

	private fun attribute(config: EGLConfig, name: Int): Int
	{
		val value = IntArray(1)
		EGL14.eglGetConfigAttrib(display, config, name, value, 0)
		return value[0]
	}

	private fun resizeCopy(width: Int, height: Int)
	{
		if(width == outputWidth && height == outputHeight)
			return
		outputWidth = width
		outputHeight = height
		// glTexStorage2D textures are immutable, so a new size needs a new texture.
		val ids = intArrayOf(copyTexture)
		GLES30.glDeleteTextures(1, ids, 0)
		GLES30.glGenTextures(1, ids, 0)
		copyTexture = ids[0]
		GLES30.glBindTexture(GLES30.GL_TEXTURE_2D, copyTexture)
		GLES30.glTexStorage2D(GLES30.GL_TEXTURE_2D, 1, GLES30.GL_RGBA8, width, height)
		GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MIN_FILTER, GLES30.GL_NEAREST)
		GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_MAG_FILTER, GLES30.GL_NEAREST)
		GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_WRAP_S, GLES30.GL_CLAMP_TO_EDGE)
		GLES30.glTexParameteri(GLES30.GL_TEXTURE_2D, GLES30.GL_TEXTURE_WRAP_T, GLES30.GL_CLAMP_TO_EDGE)
		GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, copyFramebuffer)
		GLES30.glFramebufferTexture2D(GLES30.GL_FRAMEBUFFER, GLES30.GL_COLOR_ATTACHMENT0, GLES30.GL_TEXTURE_2D, copyTexture, 0)
		check(GLES30.glCheckFramebufferStatus(GLES30.GL_FRAMEBUFFER) == GLES30.GL_FRAMEBUFFER_COMPLETE) { "Copy framebuffer incomplete" }
		Log.i(TAG, "FSR sharpening at ${width}x$height, sharpness $sharpnessPercent%")
	}

	private fun draw()
	{
		if(released)
			return
		surfaceTexture.updateTexImage()
		surfaceTexture.getTransformMatrix(texMatrix)

		// Once a second, time one frame's passes alone. Timer queries on this GPU also count
		// the wait for the decoder's frame, and that reads as a full frame interval.
		val timed = gpuNanos < 0
		if(timed)
			GLES30.glFinish()
		val start = System.nanoTime()

		val yuvRcas = yuvRcasProgram()
		if(yuvRcas != 0)
			pass(yuvRcas, 0, GLES11Ext.GL_TEXTURE_EXTERNAL_OES, externalTexture, texMatrix)
		else
		{
			pass(copyProgram, copyFramebuffer, GLES11Ext.GL_TEXTURE_EXTERNAL_OES, externalTexture, texMatrix)
			pass(rcasProgram, 0, GLES30.GL_TEXTURE_2D, copyTexture, identity)
		}

		if(timed)
		{
			GLES30.glFinish()
			gpuNanos = System.nanoTime() - start
		}
		EGL14.eglSwapBuffers(display, window)
		drawn++
		logStats()
	}

	/** The one-pass program for the current frame, or 0 when its samples need the copy. */
	private fun yuvRcasProgram(): Int
	{
		if(!yuvTarget || Build.VERSION.SDK_INT < Build.VERSION_CODES.TIRAMISU)
			return 0
		val space = surfaceTexture.dataSpace
		// Video range only: the shader stretches luma from 16 to 235 itself.
		val limited = DataSpace.getRange(space) == DataSpace.RANGE_LIMITED
		val standard = when
		{
			space == LEGACY_BT709 || (limited && DataSpace.getStandard(space) == DataSpace.STANDARD_BT709) -> "itu_709"
			space == LEGACY_BT601_625 || space == LEGACY_BT601_525 || (limited && DataSpace.getStandard(space) in
				intArrayOf(DataSpace.STANDARD_BT601_625, DataSpace.STANDARD_BT601_525)) -> "itu_601"
			else -> return 0
		}
		return yuvRcasPrograms.getOrPut(standard) {
			try
			{
				program(VERTEX_SHADER, yuvRcasSource.replace("STANDARD", standard)).also {
					Log.i(TAG, "Sharpening $standard samples in one pass")
				}
			}
			catch(e: IllegalStateException)
			{
				Log.w(TAG, "One-pass sharpening unavailable", e)
				0
			}
		}
	}

	private fun pass(program: Int, framebuffer: Int, textureTarget: Int, texture: Int, matrix: FloatArray)
	{
		GLES30.glBindFramebuffer(GLES30.GL_FRAMEBUFFER, framebuffer)
		GLES30.glViewport(0, 0, outputWidth, outputHeight)
		GLES30.glUseProgram(program)
		GLES30.glActiveTexture(GLES30.GL_TEXTURE0)
		GLES30.glBindTexture(textureTarget, texture)
		GLES30.glUniform1i(GLES30.glGetUniformLocation(program, "uSource"), 0)
		GLES30.glUniformMatrix4fv(GLES30.glGetUniformLocation(program, "uTexMatrix"), 1, false, matrix, 0)
		GLES30.glUniform1f(GLES30.glGetUniformLocation(program, "uSharpness"), sharpness)
		GLES30.glUniform2f(GLES30.glGetUniformLocation(program, "uPixel"), 1f / outputWidth, 1f / outputHeight)
		GLES30.glDrawArrays(GLES30.GL_TRIANGLES, 0, 3)
	}

	private fun logStats()
	{
		val now = SystemClock.elapsedRealtime()
		if(now - statsStart < 1000)
			return
		Log.i(TAG, "drawn $drawn per ${now - statsStart} ms, GPU %.2f ms for one frame".format(gpuNanos / 1e6))
		drawn = 0
		gpuNanos = -1
		statsStart = now
	}

	private fun tearDown()
	{
		released = true
		if(::surfaceTexture.isInitialized)
		{
			surfaceTexture.setOnFrameAvailableListener(null)
			input.release()
			surfaceTexture.release()
		}
		if(!::display.isInitialized)
			return
		if(::context.isInitialized && context != EGL14.EGL_NO_CONTEXT)
		{
			GLES30.glDeleteFramebuffers(1, intArrayOf(copyFramebuffer), 0)
			GLES30.glDeleteTextures(2, intArrayOf(copyTexture, externalTexture), 0)
			GLES30.glDeleteProgram(copyProgram)
			GLES30.glDeleteProgram(rcasProgram)
			yuvRcasPrograms.values.forEach { GLES30.glDeleteProgram(it) }
		}
		EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT)
		if(::window.isInitialized)
			EGL14.eglDestroySurface(display, window)
		if(::context.isInitialized)
			EGL14.eglDestroyContext(display, context)
		EGL14.eglTerminate(display)
	}
}

private fun shader(type: Int, source: String): Int
{
	val shader = GLES30.glCreateShader(type)
	GLES30.glShaderSource(shader, source)
	GLES30.glCompileShader(shader)
	val status = IntArray(1)
	GLES30.glGetShaderiv(shader, GLES30.GL_COMPILE_STATUS, status, 0)
	check(status[0] != 0) { "Shader compile failed: ${GLES30.glGetShaderInfoLog(shader)}" }
	return shader
}

private fun program(vertex: String, fragment: String): Int
{
	val program = GLES30.glCreateProgram()
	val vs = shader(GLES30.GL_VERTEX_SHADER, vertex)
	val fs = shader(GLES30.GL_FRAGMENT_SHADER, fragment)
	GLES30.glAttachShader(program, vs)
	GLES30.glAttachShader(program, fs)
	GLES30.glLinkProgram(program)
	GLES30.glDeleteShader(vs)
	GLES30.glDeleteShader(fs)
	val status = IntArray(1)
	GLES30.glGetProgramiv(program, GLES30.GL_LINK_STATUS, status, 0)
	check(status[0] != 0) { "Program link failed: ${GLES30.glGetProgramInfoLog(program)}" }
	return program
}
