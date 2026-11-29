# RustikCG Management System

The first release is a native Linux application for administrators. It signs in through the RustikCG Express API, supports the existing email and authenticator-app challenges, and shows a searchable, paginated directory of users. The overview counts registered accounts, verified email addresses, and administrator accounts.

## Build and try the Linux application

Install the development packages on Linux Mint, Ubuntu, or Debian, then run the build.

~~~bash
sudo apt install build-essential pkg-config libgtk-3-dev libcurl4-openssl-dev libjson-c-dev
make
~~~

The integration targets the RustikCG `test` branch at commit `496500c`. Run the following from the root of a RustikCG test checkout and adjust the path to the extracted package.

~~~bash
git apply --check /path/to/sgr-rustikcg/integration/rustikcg-api.patch
git apply /path/to/sgr-rustikcg/integration/rustikcg-api.patch
~~~

Rebuild the backend in your test environment. For a PostgreSQL volume created before two-factor authentication was introduced, check that the existing migration `003_add_two_factor_authentication.sql` has been applied. The integration adds one read endpoint and requires no additional migrations or Node.js packages.

Sign in with an existing `ADMIN` account that has verified its email and enabled two-factor authentication. The app uses the same login credentials as RustikCG.

If your test database has no administrator, register a dedicated account on the test site, verify its email, and enable two-factor authentication. The maintainer can assign the initial role from a `psql` session connected to the test database. Check the database name before running the update. It should return one row.

~~~sql
SELECT current_database();
\prompt 'Verified test account email: ' test_admin_email
UPDATE users
SET role = 'ADMIN'
WHERE email = lower(:'test_admin_email')
  AND role = 'USER'
  AND email_verified
  AND two_factor_method IN ('EMAIL', 'TOTP')
RETURNING id, role;
~~~

Run this command for the standard local test instance.

~~~bash
./sgr-rustikcg
~~~

The default API origin is `http://localhost:8080`. Set `RUSTIKCG_API_ORIGIN` if your test instance uses a different address. Use the same origin as the backend's `APP_ORIGIN`, including the port when applicable. The URL should contain the scheme, host, and optional port.

~~~bash
RUSTIKCG_API_ORIGIN='https://rustikcg-test.example.com' ./sgr-rustikcg
~~~

HTTPS uses the system certificate trust store. Plain HTTP is available on loopback for local development. The application keeps its session cookie in memory. The existing logout API clears the cookie on the current client. Server-side session revocation is a separate feature.

## Data and access

~~~mermaid
flowchart TD
    Desktop["Linux desktop in C"] --> API["Express API"]
    Mobile["Future mobile app"] --> API
    Site["Public website"] --> API
    API --> PG["PostgreSQL"]
    API -.-> Storage["Private file storage"]
~~~

- PostgreSQL is the source of truth for customers, roles, bookings, rentals, visits, payments, expenses, discounts, and audit events. File records will contain an opaque storage key, document type, related entity, content type, size, and timestamps.
- The remote storage server will hold PDFs, receipts, payment proofs, tax invoices, and document images. When a user requests a file, Express will verify the permission for the specific document and then stream it or issue a short-lived signed link. The storage service credentials stay on the server.
- The Linux and mobile apps use the same HTTPS API. Express validates each permission and queries PostgreSQL for the current role. The public site continues to serve customers.

### Access matrix from the diagram

The colors below identify the staff views. An administrator has access to every row. The current database supports only customer and administrator roles. Legal and accounting roles require an additive migration.

| Color | Roles with access | Features | Dashboard |
| --- | --- | --- | --- |
| Orange | Administrator | Create, promote, block, and delete users. View rentals and payment proofs. Generate receipts. View recent payments and visits. Manage fixed expenses, reports and discount coupons. Create and edit bookings. View database and application logs. | Monthly, annual, and lifetime rentals. Registered, blocked, and deleted users. Gross and net profit over three years. Total expenses and expenses over three years. The rental/visit metric shown in the diagram. |
| Cyan | Lawyer, administrator | View contracts, tenants' documents, and company documents. | — |
| Green | Accountant, administrator | View tax invoices. | Declared profit. |

Customer accounts have access to their own customer features. Staff permissions are checked by Express for every resource. For example, the UI can hide the invoice screen for a lawyer, and the API still has to refuse that lawyer's request for an invoice.

## Initial API contract

| Method and path | Behavior |
| --- | --- |
| `POST /api/auth/login` | Existing password login. Depending on the account, the API creates a session or returns a two-factor challenge. |
| `POST /api/auth/login/2fa` | Existing endpoint. Accepts `mfaToken` and a six-digit `code`. |
| `GET /api/users/admin/v1?page=1&q=` | New read endpoint. Requires an administrator session, a current administrator role, a verified email, and current two-factor enrollment. Returns `operator`, global `summary`, up to 25 `users`, `page`, and `hasNext`. |
| `POST /api/auth/logout` | Existing endpoint. The application clears its in-memory cookie even if the server is unreachable. |

The directory response contains name, email, role, and email-verification state. Searches are case-insensitive and treat text literally. An omitted page defaults to the first page. Common responses are `400` for invalid query values, `401` for missing or expired authentication, and `403` for insufficient permissions or required two-factor enrollment. The response has `Cache-Control: no-store`.

## Delivery order

1. **Staff access and audit.** Define permission checks for each operation. Add legal and accounting roles. Support account invitations, role assignment, and account blocking. Enforce immediate session revocation after blocking, privilege changes, or manual logout. Record who performed each privileged action, when, and on which record. Agree on deletion and retention rules before implementing account deletion.
2. **Visits, bookings, and rentals.** Reference existing customer records from the booking model. Define when a booking becomes a confirmed rental and enforce availability in the database so simultaneous requests cannot confirm overlapping rentals. Implement visit status and define the numerator and denominator for the visit metric before reporting it.
3. **Private documents and finances.** Integrate storage, add document-level access, and support contracts, invoices, proofs, and receipts. Add payments, fixed expenses, coupons, and reports. Define gross, net, and declared profit separately with their data sources. Expose curated audit events through the application for administrator review.
4. **Mobile.** Reuse the versioned API and permission model. For centralized identity, use a native-app sign-in flow such as OpenID Connect Authorization Code with PKCE through the system browser. Use platform-provided protected storage for any credentials that must persist.

Before enabling the staff API in production, restrict management routes to a private entry point such as a VPN, enforce staff MFA at sign-in, and give staff sessions an explicit expiry and revocation policy. The current session JWT does not record the factor used to sign in. The MVP verifies current enrollment, and the desktop follows the existing login challenge when it is issued.

References include [OWASP REST Security](https://cheatsheetseries.owasp.org/cheatsheets/REST_Security_Cheat_Sheet.html), [OWASP Authorization](https://cheatsheetseries.owasp.org/cheatsheets/Authorization_Cheat_Sheet.html), and [RFC 8252](https://www.rfc-editor.org/rfc/rfc8252.html).
