// Shared by the GLX and Vulkan backends. No logging during the timed span.
stencilProfile_t *rb_stencilProfile;
static void RB_StencilProfileView( void ) {
	static stencilProfile_t views[1024];
	static int count;
	stencilProfile_t *v;
	rb_stencilProfile = NULL;
	if ( !r_stencilStats->integer || !ri.Microseconds ) {
		int i;
		for ( i = 0; i < count; ++i ) {
			v = &views[i];
			ri.Printf( PRINT_ALL, "stencil-view %d %d %lld %lld %lld %lld %lld %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d %d\n",
				i, v->viewTime, (long long)( i ? v->timeUs - views[i-1].timeUs : 0 ),
				(long long)v->prepUs, (long long)v->joinUs, (long long)v->inlineUs, (long long)v->volumeUs,
				v->workers, v->jobs, v->vertices, v->hits, v->misses, v->volumes, v->edgeHits, v->sideHits, v->sides,
				v->sourceVerts, v->drawVerts, v->xyzBytes, v->indexBytes, v->compact, v->streamed, v->uploadBytes );
		}
		count = 0;
		return;
	}
	if ( count >= ARRAY_LEN( views ) || ( backEnd.refdef.rdflags & RDF_NOWORLDMODEL ) ||
		R_ViewPassIsPortal( &backEnd.viewParms ) ) {
		return;
	}
	v = &views[count++];
	Com_Memset( v, 0, sizeof( *v ) );
	v->timeUs = ri.Microseconds();
	v->viewTime = backEnd.refdef.time;
	if ( r_stencilStats->integer >= 2 ) {
		rb_stencilProfile = v;
	}
}
