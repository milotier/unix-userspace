#ifndef BALLOC_H
#define BALLOC_H

// The compiler makes many small allocations, which are
// often used during the entire lifespan of the program.
// Therefore, it is more efficient to use a simple bump
// allocator for this, which is very fast but can only
// deallocate everything at the same time.

void *bmalloc(size_t size);
void *bmallocarray(size_t nmemb, size_t size);
void *bresize(void *ptr, size_t size);
void *bresizearray(void *ptr, size_t nmemb, size_t size);

#endif
