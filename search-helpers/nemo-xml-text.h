/* Nemo is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as
 * published by the Free Software Foundation; either version 2 of the
 * License, or (at your option) any later version.
 *
 * Nemo is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program; see the file COPYING.  If not,
 * write to the Free Software Foundation, Inc., 51 Franklin Street - Suite 500,
 * Boston, MA 02110-1335, USA.
 */

#ifndef NEMO_XML_TEXT_H
#define NEMO_XML_TEXT_H

#include <glib.h>
#include <string.h>

/* Shared by the helpers that get text out of XML. */

static gchar *
run_regex_replace (const gchar  *pattern,
                   gchar        *input,
                   const gchar  *replacement,
                   GError      **error)
{
    GRegex *re;
    gchar *out;

    out = NULL;

    re = g_regex_new (pattern,
                      G_REGEX_OPTIMIZE,
                      0,
                      error);

    if (re == NULL) {
        return NULL;
    }

    out = g_regex_replace_literal (re, input, -1, 0, replacement, 0, error);
    g_free (input);
    g_regex_unref (re);

    return out;
}

static gboolean
decode_entity (const GMatchInfo *match_info,
               GString          *result,
               gpointer          user_data G_GNUC_UNUSED)
{
    g_autofree gchar *entity = g_match_info_fetch (match_info, 1);

    if (entity[0] == '#') {
        gboolean hex = entity[1] == 'x';
        gint64 c = g_ascii_strtoll (entity + (hex ? 2 : 1), NULL, hex ? 16 : 10);

        if (c > 0 && c <= 0x10FFFF && g_unichar_validate ((gunichar) c)) {
            g_string_append_unichar (result, (gunichar) c);
        }
    } else if (g_str_equal (entity, "amp")) {
        g_string_append_c (result, '&');
    } else if (g_str_equal (entity, "lt")) {
        g_string_append_c (result, '<');
    } else if (g_str_equal (entity, "gt")) {
        g_string_append_c (result, '>');
    } else if (g_str_equal (entity, "quot")) {
        g_string_append_c (result, '"');
    } else {
        g_string_append_c (result, '\'');
    }

    return FALSE;
}

/* To be used once the markup is gone. Takes ownership of input. */
static gchar *
decode_entities (gchar   *input,
                 GError **error)
{
    GRegex *re;
    gchar *out;

    re = g_regex_new ("&(amp|lt|gt|quot|apos|#[0-9]{1,7}|#x[0-9a-fA-F]{1,6});", G_REGEX_OPTIMIZE, 0, NULL);
    out = g_regex_replace_eval (re, input, -1, 0, 0, decode_entity, NULL, error);
    g_free (input);
    g_regex_unref (re);

    return out;
}

#endif /* NEMO_XML_TEXT_H */
