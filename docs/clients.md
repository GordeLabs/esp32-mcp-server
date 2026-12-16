# Connecting an MCP client

The board's **Connect an agent** tab fills in these lines with your board's real address and token, so
copying them from there is easier. In the examples below, `greenhouse` is the board name and `emcp_…`
is the token.

If `.local` names don't resolve on your network (some Android phones and Windows setups have this
problem), use the board's IP address instead. The Connect tab shows it.

## Claude Code

```sh
claude mcp add --transport http greenhouse http://greenhouse.local/mcp \
  --header "Authorization: Bearer emcp_…"
```

## Claude Desktop

Claude Desktop starts local servers, so it reaches the board through
[`mcp-remote`](https://www.npmjs.com/package/mcp-remote). This needs Node.js 18 or newer. Edit
`claude_desktop_config.json`:

```json
{
  "mcpServers": {
    "greenhouse": {
      "command": "npx",
      "args": ["-y", "mcp-remote", "http://greenhouse.local/mcp", "--allow-http", "--no-oauth",
               "--header", "Authorization:${AUTH}"],
      "env": { "AUTH": "Bearer emcp_…" }
    }
  }
}
```

The token goes in `env` because spaces inside `args` break on some systems.

## Cursor

`~/.cursor/mcp.json`:

```json
{ "mcpServers": { "greenhouse": { "url": "http://greenhouse.local/mcp",
  "headers": { "Authorization": "Bearer emcp_…" } } } }
```

## VS Code

`.vscode/mcp.json`:

```json
{ "servers": { "greenhouse": { "type": "http", "url": "http://greenhouse.local/mcp",
  "headers": { "Authorization": "Bearer emcp_…" } } } }
```

## Clients that can't send headers

Put the token in the path instead: `http://greenhouse.local/mcp/emcp_…`. Anyone who sees this URL
can control the board, so treat it like a password.

## Read-only access

Pick **Read only** on the Connect tab and copy that snippet instead. Agents that use the read-only token can call `describe`, `read` and
`history`, but `set` and `pulse` don't appear for them.
