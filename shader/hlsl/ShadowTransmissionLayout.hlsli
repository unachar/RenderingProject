#ifndef RP_SHADOW_TRANSMISSION_LAYOUT_INCLUDED
#define RP_SHADOW_TRANSMISSION_LAYOUT_INCLUDED

// Shared resource contract: the raster transmission producer allocates two
// square, single-mip arrays. Standalone SurfaceLighting clients can omit this
// header and sample their own (possibly rectangular) transmission views.
#define RP_SHADOW_TRANSMISSION_EXTENT 512u

#endif
