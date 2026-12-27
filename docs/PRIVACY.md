# Privacy

Melee HD only talks to the internet when you use **Online**. Same Wi-Fi, Nearby and offline play never contact the online service.

## What `melee.psvita.dev` Keeps

The online service is a small community server on Cloudflare. It keeps:

- **Your account:** the display name you choose, your connect code, your region, and a one-way hash of your console's account token (not the token itself). The token lives only on your Vita, in `ux0:data/melee-hd/online/online.dat`.
- **Your results:** ratings, ranks, wins and losses, ranked sets and matches, head-to-head records, the characters you play, and how often you leave or drop out of matches.
- **Your friends list,** blocks and mutes.
- **Connection numbers without names:** how long sessions lasted, the input delay, and resent or dropped packets, so problems can be spotted and fixed.

Your name, rank and results show on the public [leaderboard](https://melee.psvita.dev/leaderboard).

## Your Network Address

- **While you're in a room**, the service keeps the address your Vita connects from with your seat, so the players in that room can reach each other. It's deleted when you leave the room or the room closes.
- **Rate limits** use your address only in the server's memory; it's never written down.
- **To slow down code guessing,** the server keeps a short fingerprint of your address made with a secret that changes every day, and drops it the next day.
- **Your opponent can see your address** in a direct match, as with any peer-to-peer game. Turn on **Relay Only** in Online → Settings to connect through the relay instead (the relay has a daily limit).

## Old Accounts

Accounts that signed up but never played a match are removed after a while. Accounts that have played are kept for the leaderboard and match history.

The service is run on a best-effort basis. Nothing is sold, and nothing is shared beyond Cloudflare, which hosts it.
