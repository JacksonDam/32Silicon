// A new movie draws into the port that is current when it is made: a program need not call SetMovieGWorld.
#include <stdio.h>
#include "qt_decls.h"

extern void GetMovieGWorld(Movie movie, CGrafPtr *port, GDHandle *gdh);

int main(void)
{
    EnterMovies();
    Rect bounds = {0, 0, 40, 80};
    GWorldPtr world = NULL;
    CGrafPtr old;
    GDHandle device;
    NewGWorld(&world, 32, &bounds, NULL, NULL, 0);
    GetGWorld(&old, &device);
    SetGWorld(world, NULL);
    Movie movie = NewMovie(newMovieActive);
    SetGWorld(old, device);

    CGrafPtr port = NULL;
    GetMovieGWorld(movie, &port, NULL);
    printf("draws into the port current when made: %s\n", port == world ? "yes" : "no");

    DisposeMovie(movie);
    DisposeGWorld(world);
    return 0;
}
