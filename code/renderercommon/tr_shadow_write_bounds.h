// Model-space box for one complete, ordered IQM batch in a shadow scope.
// Only pre-bias positions are reusable. Project again for every cascade.
typedef struct {
	float mins[4], maxs[4];
	qboolean valid;
} csmWriteBounds_t;
