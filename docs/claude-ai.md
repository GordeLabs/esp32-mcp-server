# Using the board from claude.ai and the Claude mobile app

claude.ai connects to MCP servers from Anthropic's cloud, not from your computer. So it can't reach
`greenhouse.local` on your home network. You need a tunnel: a small program on a computer at home
that gives the board a public HTTPS address.

The simplest tunnel is a free Cloudflare quick tunnel. It needs no account.

1. Install `cloudflared` on any computer on the same network as the board (Windows, macOS, Linux or a
   Raspberry Pi): https://developers.cloudflare.com/cloudflare-one/connections/connect-networks/downloads/
2. Run it with the board's IP address (the Connect tab shows it):

   ```sh
   cloudflared tunnel --url http://192.168.1.50
   ```

   It prints an address like `https://random-words.trycloudflare.com`.
3. In claude.ai, go to **Customize → Connectors → Add custom connector** (on older versions, Settings → Connectors) and paste:

   ```
   https://random-words.trycloudflare.com/mcp/emcp_…
   ```

   That is the tunnel address, then `/mcp/`, then your token. The board's Connect tab shows the exact
   path to add. Leave sign-in (OAuth) off, because the token is already in the path.
4. Start a chat, turn on the connector and ask "What's on my board?" The connector also works in the
   Claude mobile app.

Things to know:

- A quick tunnel gets a new address every time `cloudflared` restarts, and you have to update the
  connector when that happens. For a permanent address, create a named tunnel with a free Cloudflare
  account and run it as a service.
- The token is part of the URL, so anyone with the full URL can control the board. Don't share it. If it
  leaks, replace the token on the Settings tab and the old URL stops working at once.
- If you only want Claude to look at the board, use the read-only token.
