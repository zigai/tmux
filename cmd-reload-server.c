/*
 * Copyright (c) 2026
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF MIND, USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING
 * OUT OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <sys/types.h>

#include <stdlib.h>

#include "tmux.h"

/*
 * Hot-reload the tmux server binary in place without terminating panes.
 */

static enum cmd_retval	cmd_reload_server_exec(struct cmd *,
    struct cmdq_item *);

const struct cmd_entry cmd_reload_server_entry = {
	.name = "reload-server",
	.description = "Reload the tmux server binary in place.",
	.alias = NULL,

	.args = { "", 0, 1, NULL },
	.usage = "[binary-path]",

	.flags = 0,
	.exec = cmd_reload_server_exec
};

static enum cmd_retval
cmd_reload_server_exec(struct cmd *self, struct cmdq_item *item)
{
	struct args	*args = cmd_get_args(self);
	const char	*path = NULL;
	char		*cause = NULL;

	if (args_count(args) > 0)
		path = args_string(args, 0);

	if (server_reload_request(path, &cause) != 0) {
		cmdq_error(item, "%s",
		    cause != NULL ? cause : "server reload failed");
		free(cause);
		return (CMD_RETURN_ERROR);
	}
	return (CMD_RETURN_NORMAL);
}
