# Security Policy

## Reporting a vulnerability

Please report security issues privately through GitHub Security Advisories on this repository instead of opening a public issue.

Include what component is affected, how to reproduce it, and what impact it has.

## Scope

Useful reports include:

- the local control server or token handling
- the MCP bridge and its file or execution permissions
- the UI IPC socket or clipboard handling
- installer, launcher scripts, or release packaging
- crashes caused by malformed input

## Notes

kittenware runs code inside the Roblox client and exposes local execution through MCP, so access to the executor process or MCP client is equivalent to local code execution on your machine.

The control server only binds to localhost, requires the token from `control.json`, and should not be exposed to a network. Only run releases from this repository or someone you trust.

This project is not affiliated with Roblox Corporation.
