/* Shared by the GLX and Vulkan IQM loaders. */
static void R_LoadPointShadowIQM( model_t *mod, const char *name )
{
	char path[MAX_QPATH];
	model_t shadow = { 0 };
	iqmData_t *base = mod->modelData, *proxy;
	const char *a, *b;
	void *buffer = NULL;
	int size, i;
	qboolean loaded;

	if ( !base->num_surfaces || strlen( name ) + strlen( "_shadow" ) >= sizeof( path ) )
		return;
	COM_StripExtension( name, path, sizeof( path ) );
	Q_strcat( path, sizeof( path ), "_shadow.iqm" );
	size = ri.FS_ReadFile( path, &buffer );
	if ( !buffer ) return;
	loaded = R_LoadIQM( &shadow, buffer, size, path );
	ri.FS_FreeFile( buffer );
	if ( !loaded ) return;
	proxy = shadow.modelData;
	if ( !proxy->num_surfaces || proxy->num_frames || proxy->num_poses ||
	     proxy->num_joints != base->num_joints ) goto incompatible;
	a = base->jointNames;
	b = proxy->jointNames;
	for ( i = 0; i < base->num_joints; i++ ) {
		if ( strcmp( a, b ) || base->jointParents[i] != proxy->jointParents[i] ||
		     memcmp( base->bindJoints + 12*i, proxy->bindJoints + 12*i, 12*sizeof(float) ) )
			goto incompatible;
		a += strlen( a ) + 1;
		b += strlen( b ) + 1;
	}
	// Borrow the exact live pose bank, including weapon recoil, and its cull bounds.
	proxy->num_frames = base->num_frames;
	proxy->num_poses = base->num_poses;
	proxy->poses = base->poses;
	proxy->bounds = base->bounds;
	mod->pointShadowIQM = proxy;
	ri.Printf( PRINT_ALL, "Point shadow IQM: %s (%d triangles)\n", path, proxy->num_triangles );
	return;
incompatible:
	ri.Printf( PRINT_WARNING, "Ignoring incompatible point shadow IQM: %s\n", path );
}
