/* representation.h - Ask the media server for another representation of an item
 *
 * This file is part of GMediaRender.
 *
 * GMediaRender is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * GMediaRender is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Library General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with GMediaRender; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston,
 * MA 02110-1301, USA.
 *
 */

// A media server may offer an item in another form than its media file: for
// example a live stream that several renderers play in sync, or the same audio
// over another transport. It says so by ordinary HTTP content negotiation on
// the item's http:// URL:
//
//  1. The renderer sends HEAD <url> with an Accept header that lists the MIME
//     types of the representations it wants (configured with
//     --representation).
//  2. If the response is 200 with one of those types as Content-Type, the
//     renderer sends GET <url> with the same header. The first line of the
//     body is a URI, and the renderer plays it instead of <url>, provided the
//     output can play its scheme.
//  3. In every other case (another type, another status, a timeout, a URI the
//     output can't play) the renderer plays <url> as usual. A server that
//     knows nothing of representations answers the HEAD with the media's type,
//     so it costs one small request per item.
//
// The transport keeps showing the controller's URL; the controller never sees
// the other URI. Nothing is asked unless a type is configured.

#ifndef _REPRESENTATION_H
#define _REPRESENTATION_H

#include <glib.h>

// Adds a MIME type to ask for, as in an Accept header: "type/subtype",
// optionally followed by parameters, e.g. ";q=0.5" for its preference.
// Wildcards ("*/*", "audio/*") and q=0 are refused. Returns FALSE and sets
// *error if media_range isn't such a type.
gboolean representation_add(const char *media_range, GError **error);

// The Accept header for the configured types (in the order added), or NULL
// if none is configured.
const char *representation_accept_header(void);

// Whether content_type (a Content-Type value, parameters allowed) is one of
// the configured types; the comparison ignores case and parameters.
gboolean representation_is_wanted(const char *content_type);

// Forgets the configured types (for tests).
void representation_clear(void);

// The URI to play instead of uri, if uri is an http:// URL whose server offers
// a configured representation and can_play (if not NULL) accepts its URI;
// free it with g_free(). NULL: play uri itself. Blocks while it asks the
// server: up to the timeout for each of the two requests.
char *representation_resolve(const char *uri,
			     gboolean (*can_play)(const char *uri));

// Seconds for connecting and for each read. The GET's answer may come only
// once the server has set up what it offers (e.g. started a stream).
#define REPRESENTATION_TIMEOUT_S 15

#endif /* _REPRESENTATION_H */
