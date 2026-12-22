-- Optional inputs from trusted quota/invitation producers, never written by the model.
CREATE TABLE IF NOT EXISTS bot_user_signal (
  user_id integer PRIMARY KEY REFERENCES "user"(id) ON DELETE CASCADE,
  remaining_credits bigint CHECK (remaining_credits >= 0),
  credits_valid_until timestamptz,
  invitation_seq bigint NOT NULL DEFAULT 0 CHECK (invitation_seq >= 0)
);
