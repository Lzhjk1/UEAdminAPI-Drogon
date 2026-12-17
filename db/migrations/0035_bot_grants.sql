-- Dedicated bot grants. No user access or refresh tokens.
CREATE TABLE bot_grant (
  subject text PRIMARY KEY, version text UNIQUE NOT NULL,
  channel text NOT NULL CHECK (channel IN ('irc','qq','onebot')),
  device_hash text UNIQUE, pin_hash text, browser_hash text UNIQUE,
  user_id integer REFERENCES "user"(id) ON DELETE CASCADE,
  approved_at timestamptz, active boolean NOT NULL DEFAULT false,
  billing boolean NOT NULL DEFAULT false, edits boolean NOT NULL DEFAULT false,
  expires timestamptz NOT NULL, attempts integer NOT NULL DEFAULT 0,
  result text, result_until timestamptz,
  draft text, draft_op text, confirm_hash text, confirm_until timestamptz
);
CREATE INDEX bot_grant_expiry ON bot_grant(expires);
CREATE TABLE bot_audit (
  at_time timestamptz NOT NULL DEFAULT now(),
  subject text NOT NULL, operation text NOT NULL, outcome text NOT NULL
);
