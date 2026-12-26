// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

package com.metallic.chiaki.stream

import android.opengl.GLES30

internal class FsrProgram(val id: Int)
{
	val source = GLES30.glGetUniformLocation(id, "uSource")
	val texMatrix = GLES30.glGetUniformLocation(id, "uTexMatrix")
	val sharpness = GLES30.glGetUniformLocation(id, "uSharpness")
	val pixel = GLES30.glGetUniformLocation(id, "uPixel")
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

internal fun linkFsrProgram(vertex: String, fragment: String): FsrProgram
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
	return FsrProgram(program)
}
