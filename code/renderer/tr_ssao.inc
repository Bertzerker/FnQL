// Called once at the opaque boundary, before translucent effects and UI.
// All resources here belong to the scene FBO lifetime, not a loaded map.
extern qboolean GLX_PrepareSSAO( void );
extern void GLX_BindSSAO( int pass, const float *matrix, int width, int height,
	float radius, float strength, const float *viewport );
extern void GLX_UnbindSSAO( void );

static frameBuffer_t ssaoHalf;
static GLuint ssaoSceneColor;
static qboolean ssaoUnavailable;
static qboolean ssaoInvalidViewLogged;

static void FBO_CleanSSAO( void ) {
	// This view only borrows frameBuffers[0].color. Never delete its texture.
	if ( ssaoSceneColor ) {
		FBO_Bind( GL_FRAMEBUFFER, 0 );
		qglDeleteFramebuffers( 1, &ssaoSceneColor );
		ssaoSceneColor = 0;
	}
	FBO_Clean( &ssaoHalf );
	ssaoUnavailable = qfalse;
	ssaoInvalidViewLogged = qfalse;
}

static qboolean FBO_InitSSAO( int width, int height ) {
	if ( !GLX_PrepareSSAO() ||
		!FBO_CreateWithFormat( &ssaoHalf, (width + 1)/2, (height + 1)/2,
			qfalse, GL_RG16F, NULL, NULL ) ) {
		return qfalse;
	}
	// The upsampler does its own four-tap depth-aware reconstruction.
	GL_BindTexture( 0, ssaoHalf.color );
	qglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
	qglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
	qglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	qglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	GL_BindTexture( 0, 0 );
	if ( !frameBufferMultiSampling && depthFadeTextureShared ) {
		// Avoid sampling depth while attached to the draw framebuffer.
		// MSAA already uses a separate resolved depth attachment.
		qglGenFramebuffers( 1, &ssaoSceneColor );
		if ( !ssaoSceneColor ) return qfalse;
		FBO_Bind( GL_FRAMEBUFFER, ssaoSceneColor );
		qglFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
			GL_TEXTURE_2D, frameBuffers[0].color, 0 );
		if ( qglCheckFramebufferStatus( GL_FRAMEBUFFER ) != GL_FRAMEBUFFER_COMPLETE ) {
			return qfalse;
		}
	}
	FBO_BindMain();
	ri.Printf( PRINT_ALL, "GLX SSAO active: %d x %d RG16F, depth-aware upsample\n",
		ssaoHalf.width, ssaoHalf.height );
	return qtrue;
}

void FBO_DrawSSAO( void ) {
	const viewParms_t *view = &backEnd.viewParms;
	const int width = glConfig.vidWidth, height = glConfig.vidHeight;
	const float *matrix = view->projectionMatrix;
	float viewport[4];
	GLboolean mask[4];

	// CG_CalcVrect rounds both dimensions down to even numbers. A 975px
	// window therefore has a 974px GL viewport beginning at y=1.
	if ( ssaoUnavailable || backEnd.projection2D || R_ViewPassIsPortal( view ) ||
		(backEnd.refdef.rdflags & (RDF_NOWORLDMODEL | RDF_HYPERSPACE)) ) return;
	if ( view->viewportX < 0 || view->viewportY < 0 ||
		view->viewportWidth <= 0 || view->viewportHeight <= 0 ||
		view->viewportX + view->viewportWidth > width || view->viewportY + view->viewportHeight > height ||
		view->scissorWidth != view->viewportWidth || view->scissorHeight != view->viewportHeight ||
		view->scissorX != view->viewportX || view->scissorY != view->viewportY ||
		matrix[0] <= 0.0f || matrix[5] <= 0.0f || matrix[14] >= 0.0f || matrix[11] != -1.0f ) {
		if ( !ssaoInvalidViewLogged ) {
			ri.Printf( PRINT_WARNING, "GLX SSAO skipped: viewport %d,%d %dx%d in %dx%d, scissor %d,%d %dx%d, projection %g/%g/%g/%g\n",
				view->viewportX, view->viewportY, view->viewportWidth, view->viewportHeight, width, height,
				view->scissorX, view->scissorY, view->scissorWidth, view->scissorHeight, matrix[0], matrix[5], matrix[14], matrix[11] );
			ssaoInvalidViewLogged = qtrue;
		}
		return;
	}
	viewport[0] = (float)view->viewportX / width;
	viewport[1] = (float)view->viewportY / height;
	viewport[2] = (float)view->viewportWidth / width;
	viewport[3] = (float)view->viewportHeight / height;
	if ( !FBO_DepthTextureAvailable() || glConfig.numTextureUnits < 2 ||
		(frameBufferMultiSampling && !depthFadeTextureShared) ) {
		ssaoUnavailable = qtrue;
		ri.Printf( PRINT_WARNING, "GLX SSAO needs an FBO with readable opaque depth\n" );
		return;
	}
#ifdef USE_VBO
	VBO_UnBind();
#endif
	GLX_CompatUnbindMaterial();
	ARB_ProgramDisable();
	if ( !ssaoHalf.fbo && !FBO_InitSSAO( width, height ) ) {
		FBO_CleanSSAO();
		FBO_BindMain();
		ssaoUnavailable = qtrue;
		ri.Printf( PRINT_WARNING, "GLX SSAO unavailable (GLSL or half-resolution attachment)\n" );
		return;
	}
	if ( !FBO_DepthTextureReady() ) FBO_CopyDepthTexture();
	if ( !FBO_DepthTextureReady() ) return;

	GL_GetColorMask( mask );
	qglMatrixMode( GL_PROJECTION );
	qglPushMatrix();
	qglMatrixMode( GL_MODELVIEW );
	qglPushMatrix();
	RB_SetGL2D();
	FBO_Bind( GL_FRAMEBUFFER, ssaoHalf.fbo );
	GL_ColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	GL_State( GLS_DEPTHTEST_DISABLE );
	qglViewport( 0, 0, ssaoHalf.width, ssaoHalf.height );
	qglScissor( 0, 0, ssaoHalf.width, ssaoHalf.height );
	GL_BindTexture( 0, depthFadeTexture );
	GLX_BindSSAO( 0, matrix, width, height, r_ssaoRadius->value, r_ssaoStrength->value, viewport );
	RenderQuad( width, height );

	if ( ssaoSceneColor ) FBO_Bind( GL_FRAMEBUFFER, ssaoSceneColor );
	else FBO_BindMain();
	GL_ColorMask( mask[0], mask[1], mask[2], mask[3] );
	GL_State( GLS_DEPTHTEST_DISABLE | GLS_SRCBLEND_ZERO | GLS_DSTBLEND_SRC_COLOR );
	qglViewport( 0, 0, width, height );
	qglScissor( view->scissorX, view->scissorY, view->scissorWidth, view->scissorHeight );
	GL_BindTexture( 1, ssaoHalf.color );
	GL_SelectTexture( 0 );
	GLX_BindSSAO( 1, matrix, width, height, r_ssaoRadius->value, r_ssaoStrength->value, viewport );
	RenderQuad( width, height );
	GLX_UnbindSSAO();
	GL_BindTexture( 1, 0 );
	GL_BindTexture( 0, 0 );
	GL_SelectTexture( 0 );
	FBO_BindMain();

	qglMatrixMode( GL_PROJECTION );
	qglPopMatrix();
	qglMatrixMode( GL_MODELVIEW );
	qglPopMatrix();
	backEnd.projection2D = qfalse;
}
