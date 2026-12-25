/** A call this server refuses itself. It reaches the agent in the same form as an error of the engine. */
export class ArgumentError extends Error {
  constructor(
    readonly code: string,
    message: string,
    readonly data: Record<string, unknown>,
  ) {
    super(message);
    this.name = "ArgumentError";
  }
}
