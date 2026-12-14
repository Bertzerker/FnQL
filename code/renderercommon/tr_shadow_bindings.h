// An IQM section has one pose per entity in this view. Vulkan shares
// CPU-biased depth bindings within one light or one sun pass. GLX binds
// unbiased geometry across the scheduled passes and applies bias in the shader.
// Matrices and scissor remain per face/tile.
#if defined(USE_VULKAN) || defined(RENDERER_GLX)
typedef struct {
	const trRefEntity_t *entity;
	const srfIQModel_t *order[16];
	csmWriteBounds_t bounds;
	unsigned int pass;
	int count;
#ifdef USE_VULKAN
	VkBuffer buffer;
	VkDeviceSize offset;
#else
	unsigned int buffer, offset[4];
#endif
} shadowBinding_t;

static shadowBinding_t rb_shadowBindings[512];
static unsigned int rb_shadowPass;
static qboolean rb_shadowBindingActive;

void RB_ShadowBindingScope( qboolean start )
{
	rb_shadowBindingActive = start && (r_shadowReuse->integer & 4);
	if ( rb_shadowBindingActive && ++rb_shadowPass == 0 ) {
		Com_Memset( rb_shadowBindings, 0, sizeof( rb_shadowBindings ) );
		++rb_shadowPass;
	}
}

// A collision is a miss. Check the entire ordered section list, not just
// the mesh, because different cube faces can see different sections.
static shadowBinding_t *RB_ShadowBinding( void )
{
	shadowBinding_t *entry;
	unsigned int hash;
	if ( !rb_shadowBindingActive || tess.iqmSections <= 0 ||
		tess.iqmSections > ARRAY_LEN( tess.iqmOrder ) ||
		tess.numVertexes != tess.iqmVertexes || tess.numIndexes != tess.iqmIndexes ||
		tess.shader != tr.defaultShader || tess.shader->numDeforms ) {
		return NULL;
	}
	hash = (unsigned int)((uintptr_t)backEnd.currentEntity >> 4) ^
		(unsigned int)((uintptr_t)tess.iqmOrder[0] >> 3);
	entry = &rb_shadowBindings[(hash ^ (hash >> 9)) % ARRAY_LEN( rb_shadowBindings )];
	if ( entry->pass != rb_shadowPass || entry->entity != backEnd.currentEntity ||
		entry->count != tess.iqmSections ||
		memcmp( entry->order, tess.iqmOrder, tess.iqmSections * sizeof( tess.iqmOrder[0] ) ) ) {
		int i;
		entry->pass = rb_shadowPass;
		entry->entity = backEnd.currentEntity;
		entry->count = tess.iqmSections;
		for ( i = 0; i < tess.iqmSections; ++i ) {
			entry->order[i] = tess.iqmOrder[i];
		}
		entry->buffer = 0;
		entry->bounds.valid = qfalse;
	}
	return entry;
}
#else
void RB_ShadowBindingScope( qboolean start ) { (void)start; }
#endif
