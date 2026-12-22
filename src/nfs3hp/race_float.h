#pragma once

/* What a file of the race's simulation computes with: nfs::Extended, under the names Float and fp:: that
 * the drawing's files have for nfs::Float and the 24 bits of game_float.h.  Included last, so that the
 * headers before it keep the plain ones. */

#include "port.h"

#include <game_extended.h>

namespace nfs3hp
{

namespace fp = ::xfp;

namespace port
{

/* port::chopped of the race's value. */
template <class Int>
Int chopped(const nfs::Extended& value)
{
    return xfp::toInteger<Int>(xfp::chop(value));
}

}  // namespace port

}  // namespace nfs3hp
