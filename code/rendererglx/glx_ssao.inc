// Optional SSAO programs share GLx's GLSL dispatch table and context lifetime.
// Included inside namespace glx in glx_post_shader.cpp.
static PostShaderState *ssaoState;
struct SsaoProgram {
	GLuint id;
	GLint screen, projection, settings, viewport;
};
static SsaoProgram ssaoEstimate, ssaoUpsample;

static constexpr char ssaoVertexSource[] = R"GLSL(#version 120
void main() { gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex; }
)GLSL";

static constexpr char ssaoCommonSource[] = R"GLSL(#version 120
uniform sampler2D uDepth;
uniform vec4 uScreen;       // full size, half size
uniform vec4 uViewport;     // normalized scene origin and size
uniform vec4 uProjection;   // reciprocal focal lengths, -M14, 1-M10
uniform vec4 uSettings;     // radius, strength, off-axis projection offsets

float sceneDepth(vec2 uv) {
	vec2 xy = uv-uViewport.xy;
	if (min(xy.x,xy.y)<0.0 || xy.x>=uViewport.z || xy.y>=uViewport.w) return 0.0;
	float d = texture2D(uDepth, uv).r;
	// GLX renders depth-hacked view models into [0,0.3]. Sky clears to 1.
	if (d <= 0.30001 || d >= 0.9999999) return 0.0;
	return uProjection.z / max(uProjection.w - 2.0*d, 0.0000001);
}
)GLSL";

static constexpr char ssaoEstimateSource[] = R"GLSL(
vec3 viewPosition(vec2 uv, float z) {
	vec2 ndc = 2.0*(uv-uViewport.xy)/uViewport.zw - 1.0;
	return vec3((ndc+uSettings.zw)*uProjection.xy*z, z);
}
vec3 tangent(vec3 p, vec2 uv, vec2 stepUV) {
	float a = sceneDepth(uv-stepUV), b = sceneDepth(uv+stepUV);
	// Pick the side less likely to cross a silhouette.
	if (a > 0.0 && (b == 0.0 || abs(a-p.z) < abs(b-p.z)))
		return p - viewPosition(uv-stepUV, a);
	return viewPosition(uv+stepUV, b > 0.0 ? b : p.z) - p;
}
void main() {
	vec2 pixel = 1.0 / uScreen.xy;
	vec2 uv = (floor(gl_FragCoord.xy * (uScreen.xy/uScreen.zw)) + 0.5) * pixel;
	float z = sceneDepth(uv);
	gl_FragColor = vec4(0.0, z, 0.0, 1.0);
	if (z <= 0.0) return;
	float radius = uSettings.x;
	vec2 extent = 0.5 * uViewport.zw * radius / (z * uProjection.xy);
	vec2 spread = min(vec2(64.0), extent*uScreen.xy);
	if (spread.y < 1.5) return;
	vec3 p = viewPosition(uv,z);
	vec3 normal = normalize(cross(tangent(p,uv,vec2(0.0,pixel.y)),
	                              tangent(p,uv,vec2(pixel.x,0.0))));
	// Eight deterministic golden-angle samples, no temporal jitter.
	vec2 dir = vec2(0.92387953,0.38268343);
	float sum = 0.0;
	for (int i=0; i<8; ++i) {
		vec2 delta = floor(dir * spread * ((float(i)+1.0)/8.0) + 0.5);
		dir = mat2(-0.73736888,0.67549029,-0.67549029,-0.73736888) * dir;
		vec2 tap = uv + delta*pixel;
		if (min(tap.x,tap.y) <= 0.0 || max(tap.x,tap.y) >= 1.0) continue;
		float t = sceneDepth(tap);
		if (t <= 0.0) continue;
		vec3 v = viewPosition(tap,t) - p;
		float d2 = max(dot(v,v),0.00001);
		float falloff = max(1.0 - d2/(radius*radius), 0.0);
		sum += max(dot(normal,v)*inversesqrt(d2)-0.07,0.0) * falloff;
	}
	gl_FragColor.r = min(1.0, sum*0.375) * smoothstep(1.5,4.0,spread.y);
}
)GLSL";

static constexpr char ssaoUpsampleSource[] = R"GLSL(
uniform sampler2D uAO;
vec2 weightedAO(vec2 pixel, float z, float w) {
	vec2 aoZ = texture2D(uAO,(pixel+0.5)/uScreen.zw).rg;
	float dz = abs(aoZ.y-z);
	float tolerance = max(0.5,min(0.015*z,0.25*uSettings.x));
	w *= aoZ.y > 0.0 ? max(0.0,1.0-dz/tolerance) : 0.0;
	return vec2(aoZ.x,1.0)*w;
}
void main() {
	vec2 uv = gl_FragCoord.xy/uScreen.xy;
	float z = sceneDepth(uv);
	gl_FragColor = vec4(1.0);
	if (z <= 0.0) return;
	vec2 pos = uv*uScreen.zw-0.5;
	vec2 base = floor(pos), f = fract(pos);
	vec2 s = weightedAO(base,z,(1.0-f.x)*(1.0-f.y))
	       + weightedAO(base+vec2(1.0,0.0),z,f.x*(1.0-f.y))
	       + weightedAO(base+vec2(0.0,1.0),z,(1.0-f.x)*f.y)
	       + weightedAO(base+vec2(1.0,1.0),z,f.x*f.y);
	gl_FragColor.rgb = vec3(1.0 - uSettings.y * s.x / max(s.y,0.01));
}
)GLSL";

static bool CompileSsaoProgram( SsaoProgram &program, const char *body ) {
	auto &gl = ssaoState->fns;
	const auto version = PostShaderSourceTarget::Glsl120;
	char fragment[6144];
	const int length = std::snprintf( fragment, sizeof(fragment), "%s%s", ssaoCommonSource, body );
	if ( length < 0 || static_cast<size_t>(length) >= sizeof(fragment) ) return false;
	const GLuint vs = GLX_PostShader_CompileShader( ssaoState, GL_VERTEX_SHADER, ssaoVertexSource, version, 0 );
	if ( !vs ) return false;
	const GLuint fs = GLX_PostShader_CompileShader( ssaoState, GL_FRAGMENT_SHADER, fragment, version, 0 );
	if ( fs ) {
		program.id = gl.CreateProgram();
		if ( program.id ) {
			gl.AttachShader( program.id, vs );
			gl.AttachShader( program.id, fs );
			gl.LinkProgram( program.id );
		}
		gl.DeleteShader( fs );
	}
	gl.DeleteShader( vs );
	if ( !program.id ) return false;
	GLint ok = 0;
	gl.GetProgramiv( program.id, GL_LINK_STATUS, &ok );
	if ( !ok ) {
		GLX_PostShader_PrintObjectLog( *ssaoState, program.id, qtrue, PRINT_WARNING );
		return false;
	}
	program.screen = gl.GetUniformLocation( program.id, "uScreen" );
	program.viewport = gl.GetUniformLocation( program.id, "uViewport" );
	program.projection = gl.GetUniformLocation( program.id, "uProjection" );
	program.settings = gl.GetUniformLocation( program.id, "uSettings" );
	gl.UseProgram( program.id );
	gl.Uniform1i( gl.GetUniformLocation( program.id, "uDepth" ), 0 );
	gl.Uniform1i( gl.GetUniformLocation( program.id, "uAO" ), 1 );
	gl.UseProgram( 0 );
	return true;
}

static void FreeSsaoPrograms( qboolean canDelete ) {
	if ( ssaoState && canDelete && ssaoState->fns.DeleteProgram ) {
		if ( ssaoEstimate.id ) ssaoState->fns.DeleteProgram( ssaoEstimate.id );
		if ( ssaoUpsample.id ) ssaoState->fns.DeleteProgram( ssaoUpsample.id );
	}
	ssaoEstimate = {};
	ssaoUpsample = {};
}

extern "C" qboolean GLX_PrepareSSAO( void ) {
	if ( !ssaoState || !ssaoState->ready ) return qfalse;
	if ( ssaoEstimate.id && ssaoUpsample.id ) return qtrue;
	GLX_PostShader_Unbind( ssaoState );
	if ( CompileSsaoProgram( ssaoEstimate, ssaoEstimateSource ) &&
		CompileSsaoProgram( ssaoUpsample, ssaoUpsampleSource ) ) return qtrue;
	FreeSsaoPrograms( qtrue );
	return qfalse;
}

extern "C" void GLX_BindSSAO( int pass, const float *matrix, int width, int height,
	float radius, float strength, const float *viewport ) {
	const SsaoProgram &program = pass ? ssaoUpsample : ssaoEstimate;
	auto &gl = ssaoState->fns;
	gl.UseProgram( program.id );
	ssaoState->currentProgram = program.id;
	gl.Uniform4f( program.screen, float(width), float(height), float((width+1)/2), float((height+1)/2) );
	gl.Uniform4f( program.viewport, viewport[0], viewport[1], viewport[2], viewport[3] );
	gl.Uniform4f( program.projection, 1.0f/matrix[0], 1.0f/matrix[5], -matrix[14], 1.0f-matrix[10] );
	gl.Uniform4f( program.settings, radius, strength, matrix[8], matrix[9] );
}

extern "C" void GLX_UnbindSSAO( void ) {
	GLX_PostShader_Unbind( ssaoState );
}
